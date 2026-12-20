/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 计算根参数状态的单测（meson test，套件 d3d12，名称 D12-BIND-RARG）。
 *
 * 根签名经 d3d12_root_signature_create 建成。描述符堆经
 * d3d12_descriptor_heap_create 建成，对象类型是 D3D12DDI_HT_DESCRIPTOR_HEAP。
 * 根参数只有探针 -tex 的 tex_minlod 一组来自开发板实收，见
 * case_apply_board_minlod；其余用例的根参数按公开构造取设想值。空根签名按开发板
 * 实测：1.2 版、0 个参数、Flags=0、NodeMask=1。根参数五种类型都出现在交错
 * 签名里。核心层回调版本
 * 0x0062、GPU 号 0xa8670005 是开发板实测，由假后端在建设备时交回。
 *
 * 着色器可见堆会把映射到的内存全部写成 0。建这种堆之前打开可写映射。
 *
 * 上传经假后端核对调用。假后端记下阶段、四套集合与推常量的双字个数，不复制
 * 推常量的内容。成功之后，state.push 的前 push_constant_dwords 个字就是交出去
 * 的那一段。图形上传（d3d12_root_apply_graphics）与七个图形入口走同一套用例
 * 设施：阶段是全部图形阶段，归属按 push_owner 核对。
 */
// 文档：D12-BIND-RARG

#include "d3d12_adapter.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "d3d12_cmd_root.h"
#include "d3d12_descriptor_heap.h"
#include "d3d12_device.h"
#include "d3d12_fake_backend.h"
#include "d3d12_fake_rt.h"
#include "d3d12_log.h"
#include "d3d12_root_signature.h"

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

static char sink_buf[256 * 1024];
static size_t sink_len;
static SRWLOCK sink_lock = SRWLOCK_INIT;
static char saved_verbose[64];
static int saved_verbose_present;

static void
sink_collect(const char *line, void *user)
{
   size_t n = strlen(line);

   (void)user;
   AcquireSRWLockExclusive(&sink_lock);
   if (sink_len + n + 1 <= sizeof(sink_buf)) {
      memcpy(sink_buf + sink_len, line, n + 1);
      sink_len += n;
   }
   ReleaseSRWLockExclusive(&sink_lock);
}

static void
sink_reset(void)
{
   AcquireSRWLockExclusive(&sink_lock);
   sink_len = 0;
   sink_buf[0] = '\0';
   ReleaseSRWLockExclusive(&sink_lock);
   d3d12_log_reset_for_test();
}

/* 只清本次看到的行，不重置“只写一次”的计数。 */
static void
sink_clear(void)
{
   AcquireSRWLockExclusive(&sink_lock);
   sink_len = 0;
   sink_buf[0] = '\0';
   ReleaseSRWLockExclusive(&sink_lock);
}

static int
sink_contains(const char *sub)
{
   int found;

   AcquireSRWLockExclusive(&sink_lock);
   found = strstr(sink_buf, sub) != NULL;
   ReleaseSRWLockExclusive(&sink_lock);
   return found;
}

/* 本段日志里某一子串出现的次数，用来核对“只写一行”。 */
static int
sink_count(const char *sub)
{
   const char *p;
   int n = 0;

   AcquireSRWLockExclusive(&sink_lock);
   p = sink_buf;
   while ((p = strstr(p, sub)) != NULL) {
      n++;
      p += strlen(sub);
   }
   ReleaseSRWLockExclusive(&sink_lock);
   return n;
}

/* VkShaderStageFlags 的三个阶段，与上传交给后端的 stages 相同。 */
#define APPLY_STAGE_COMPUTE 0x20u
#define APPLY_STAGE_ALL_GRAPHICS 0x1Fu
#define APPLY_STAGE_RAYTRACING 0x3F00u

static int bind_mark;

static void
bind_mark_now(void)
{
   bind_mark = d3d12_fake_backend_bind_call_count();
}

static int
bind_count_since(const char *name)
{
   int n = d3d12_fake_backend_bind_call_count();
   int i;
   int count = 0;

   for (i = bind_mark; i < n; i++) {
      const struct d3d12_fake_backend_bind_call *rec =
         d3d12_fake_backend_bind_call(i);

      if (rec != NULL && rec->name != NULL && strcmp(rec->name, name) == 0)
         count++;
   }
   return count;
}

static const struct d3d12_fake_backend_bind_call *
bind_last_since(const char *name)
{
   int n = d3d12_fake_backend_bind_call_count();
   int i;
   const struct d3d12_fake_backend_bind_call *found = NULL;

   for (i = bind_mark; i < n; i++) {
      const struct d3d12_fake_backend_bind_call *rec =
         d3d12_fake_backend_bind_call(i);

      if (rec != NULL && rec->name != NULL && strcmp(rec->name, name) == 0)
         found = rec;
   }
   return found;
}

static void *
apply_cmd(void)
{
   return (void *)(uintptr_t)0xC14u;
}

static struct d3d12_fake_rt rt;
static struct d3d12_device dev_mem;
static UINT baseline_allocations;

static struct d3d12_root_heaps heaps;
static struct d3d12_root_state state;
static struct d3d12_root_state gfx_state; /* 图形绑定点的根参数状态 */

static HRESULT
apply(void *cmdbuf)
{
   return d3d12_root_apply_compute(&dev_mem, &heaps, &state, cmdbuf);
}

static HRESULT
apply_graphics(void *cmdbuf)
{
   return d3d12_root_apply_graphics(&dev_mem, &heaps, &gfx_state, cmdbuf);
}

static HRESULT
apply_raytracing(void *static_sampler_set, void *cmdbuf)
{
   return d3d12_root_apply_raytracing(&dev_mem, &heaps, &state,
                                      static_sampler_set, cmdbuf);
}

/* 空根签名句柄：pDrvPrivate 为空，表示取消当前根签名。 */
static D3D12DDI_HROOTSIGNATURE
make_null_rs(void)
{
   D3D12DDI_HROOTSIGNATURE h;

   memset(&h, 0, sizeof(h));
   return h;
}

static D3D12DDI_HDEVICE
make_device(void)
{
   D3D12DDI_HDEVICE hDevice;

   memset(&hDevice, 0, sizeof(hDevice));
   hDevice.pDrvPrivate = &dev_mem;
   return hDevice;
}

static void
create_device(void)
{
   D3D12DDIARG_CREATEDEVICE_0109 args;
   D3D12DDI_HADAPTER hAdapter;

   d3d12_fake_rt_init(&rt);
   d3d12_fake_backend_install();
   memset(&dev_mem, 0, sizeof(dev_mem));
   memset(&hAdapter, 0, sizeof(hAdapter));
   hAdapter.pDrvPrivate = (void *)0x55667788;
   memset(&args, 0, sizeof(args));
   args.hRTDevice.handle = &rt;
   /* 开发板实测的 Interface 与 Version。核心层回调是 0062 版。 */
   args.Interface = 0x000C0050;
   args.Version = 0x006E0000;
   args.pKTCallbacks = &rt.kt_cbs;
   args.hDrvDevice.pDrvPrivate = &dev_mem;
   args.p12UMCallbacks_0062 = &rt.um_cbs;
   args.Flags = D3D12DDI_CREATE_DEVICE_FLAG_NONE;
   if (FAILED(d3d12_device_create(hAdapter, &args))) {
      fprintf(stderr, "FAIL: cannot create the test device\n");
      fails++;
   }
}

static void
destroy_device(void)
{
   d3d12_device_destroy(make_device());
}

static UINT
live_allocations(void)
{
   struct d3d12_device_live_counts live;

   d3d12_device_live_objects(&dev_mem, &live);
   return live.allocations;
}

static void
prepare(void)
{
   SetEnvironmentVariableA("RK_D3D12_VERBOSE", "0");
   sink_reset();
   d3d12_cmd_root_reset(&heaps, &state);
}

static D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001
make_desc(unsigned type, unsigned count, unsigned flags, unsigned node)
{
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 desc;

   memset(&desc, 0, sizeof(desc));
   desc.Type = (D3D12DDI_DESCRIPTOR_HEAP_TYPE)type;
   desc.NumDescriptors = count;
   desc.Flags = (D3D12DDI_DESCRIPTOR_HEAP_FLAGS)flags;
   desc.NodeMask = node;
   return desc;
}

static HRESULT
create_heap(const D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 *desc,
            unsigned char **out_mem)
{
   D3D12DDI_HDESCRIPTORHEAP hHeap;
   SIZE_T bytes;
   HRESULT hr;

   *out_mem = NULL;
   if (desc != NULL &&
       (desc->Flags & D3D12DDI_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE) != 0)
      d3d12_fake_backend_set_writable_mapping(1);
   bytes = d3d12_descriptor_heap_calc_private_size(make_device(), desc);
   if (bytes == 0)
      return E_FAIL;
   *out_mem = (unsigned char *)calloc(1, bytes);
   if (*out_mem == NULL)
      return E_OUTOFMEMORY;
   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = *out_mem;
   hr = d3d12_descriptor_heap_create(make_device(), desc, hHeap);
   if (FAILED(hr)) {
      free(*out_mem);
      *out_mem = NULL;
   }
   return hr;
}

static void
destroy_heap(unsigned char *mem)
{
   D3D12DDI_HDESCRIPTORHEAP hHeap;

   if (mem == NULL)
      return;
   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = mem;
   d3d12_descriptor_heap_destroy(make_device(), hHeap);
   free(mem);
}

static struct d3d12_descriptor_heap *
as_heap(unsigned char *mem)
{
   return (struct d3d12_descriptor_heap *)mem;
}

static D3D12DDI_HDESCRIPTORHEAP
heap_handle(unsigned char *mem)
{
   D3D12DDI_HDESCRIPTORHEAP h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = mem;
   return h;
}

static unsigned char *
create_one(unsigned type, unsigned count, unsigned flags)
{
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 desc;
   unsigned char *mem = NULL;

   desc = make_desc(type, count, flags, 1);
   CHECK(create_heap(&desc, &mem) == S_OK);
   CHECK(mem != NULL);
   return mem;
}

static unsigned char *cbv_a;
static unsigned char *cbv_b;
static unsigned char *samp;
static unsigned char *cpu_cbv;
static unsigned char *cpu_rtv;
static unsigned char *cpu_dsv;

/* 交错声明：0 CBV、1 四个根常量、2 SRV、3 描述符表、4 UAV、5 一个根常量、
 * 6 采样器描述符表。三段重排后根描述符在 0、2、4，根常量在 6 与 10，表在
 * 11 与 12，合计 13 个双字。参数 5 的可见性是像素，计算入口仍然写入。 */
#define MIX_PARAMS 7u

static D3D12DDI_DESCRIPTOR_RANGE_0013 mix_ranges[2];
static D3D12DDI_ROOT_PARAMETER_0013 mix_params[MIX_PARAMS];
static D3D12DDI_ROOT_SIGNATURE_0100 mix_rs;
static D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100 mix_args;
static unsigned char *mix_mem;

static D3D12DDI_ROOT_PARAMETER_0013 cbv_params[1];
static D3D12DDI_ROOT_SIGNATURE_0100 cbv_rs;
static D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100 cbv_args;
static unsigned char *cbv_mem;

static D3D12DDI_ROOT_SIGNATURE_0100 empty_rs;
static D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100 empty_args;
static unsigned char *empty_mem;

static unsigned char *
create_rs(const D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100 *args)
{
   D3D12DDI_HROOTSIGNATURE h;
   SIZE_T bytes;
   unsigned char *mem;

   bytes = d3d12_root_signature_calc_private_size(make_device(), args);
   CHECK(bytes > 0);
   mem = (unsigned char *)calloc(1, bytes == 0 ? 1 : bytes);
   CHECK(mem != NULL);
   if (mem == NULL)
      return NULL;
   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = mem;
   CHECK(d3d12_root_signature_create(make_device(), args, h) == S_OK);
   return mem;
}

static void
destroy_rs(unsigned char *mem)
{
   D3D12DDI_HROOTSIGNATURE h;

   if (mem == NULL)
      return;
   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = mem;
   d3d12_root_signature_destroy(make_device(), h);
   free(mem);
}

static const struct d3d12_root_signature *
rs_of(unsigned char *mem)
{
   return (const struct d3d12_root_signature *)mem;
}

static void
use_rs(unsigned char *mem)
{
   D3D12DDI_HROOTSIGNATURE h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = mem;
   d3d12_cmd_set_compute_root_signature(&heaps, &state, h);
}

/* 图形入口设根签名：入口名与命令列表表交出的相同。 */
static void
use_gfx_rs(void)
{
   D3D12DDI_HROOTSIGNATURE h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = mix_mem;
   d3d12_cmd_set_root_signature(&heaps, &gfx_state,
                                "pfnSetGraphicsRootSignature", h);
}

static void
build_signatures(void)
{
   memset(mix_ranges, 0, sizeof(mix_ranges));
   mix_ranges[0].RangeType = D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV;
   mix_ranges[0].NumDescriptors = 4;
   mix_ranges[0].BaseShaderRegister = 0;
   mix_ranges[0].RegisterSpace = 0;
   mix_ranges[0].OffsetInDescriptorsFromTableStart = D3D12_RSIG_APPEND;
   mix_ranges[1].RangeType = D3D12DDI_DESCRIPTOR_RANGE_TYPE_SAMPLER;
   mix_ranges[1].NumDescriptors = 1;
   mix_ranges[1].BaseShaderRegister = 0;
   mix_ranges[1].RegisterSpace = 0;
   mix_ranges[1].OffsetInDescriptorsFromTableStart = D3D12_RSIG_APPEND;

   memset(mix_params, 0, sizeof(mix_params));
   mix_params[0].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_CBV;
   mix_params[0].Descriptor.ShaderRegister = 0;
   mix_params[0].Descriptor.Flags = D3D12DDI_ROOT_DESCRIPTOR_FLAG_0013_NONE;
   mix_params[0].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;

   mix_params[1].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
   mix_params[1].Constants.ShaderRegister = 0;
   mix_params[1].Constants.Num32BitValues = 4;
   mix_params[1].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;

   mix_params[2].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_SRV;
   mix_params[2].Descriptor.ShaderRegister = 0;
   mix_params[2].Descriptor.Flags = D3D12DDI_ROOT_DESCRIPTOR_FLAG_0013_NONE;
   mix_params[2].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;

   mix_params[3].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
   mix_params[3].DescriptorTable.NumDescriptorRanges = 1;
   mix_params[3].DescriptorTable.pDescriptorRanges = &mix_ranges[0];
   mix_params[3].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;

   mix_params[4].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_UAV;
   mix_params[4].Descriptor.ShaderRegister = 0;
   mix_params[4].Descriptor.Flags = D3D12DDI_ROOT_DESCRIPTOR_FLAG_0013_NONE;
   mix_params[4].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;

   mix_params[5].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
   mix_params[5].Constants.ShaderRegister = 1;
   mix_params[5].Constants.Num32BitValues = 1;
   mix_params[5].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_PIXEL;

   mix_params[6].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
   mix_params[6].DescriptorTable.NumDescriptorRanges = 1;
   mix_params[6].DescriptorTable.pDescriptorRanges = &mix_ranges[1];
   mix_params[6].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;

   memset(&mix_rs, 0, sizeof(mix_rs));
   mix_rs.NumParameters = MIX_PARAMS;
   mix_rs.pRootParameters = mix_params;
   mix_rs.Flags = D3D12DDI_ROOT_SIGNATURE_FLAG_NONE;
   memset(&mix_args, 0, sizeof(mix_args));
   mix_args.Version = D3D12_RSIG_VERSION_1_2;
   mix_args.pRootSignature_1_2 = &mix_rs;
   mix_args.NodeMask = 1;
   mix_mem = create_rs(&mix_args);

   memset(cbv_params, 0, sizeof(cbv_params));
   cbv_params[0].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_CBV;
   cbv_params[0].Descriptor.Flags = D3D12DDI_ROOT_DESCRIPTOR_FLAG_0013_NONE;
   cbv_params[0].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   memset(&cbv_rs, 0, sizeof(cbv_rs));
   cbv_rs.NumParameters = 1;
   cbv_rs.pRootParameters = cbv_params;
   memset(&cbv_args, 0, sizeof(cbv_args));
   cbv_args.Version = D3D12_RSIG_VERSION_1_2;
   cbv_args.pRootSignature_1_2 = &cbv_rs;
   cbv_args.NodeMask = 1;
   cbv_mem = create_rs(&cbv_args);

   /* 开发板实测的空根签名。 */
   memset(&empty_rs, 0, sizeof(empty_rs));
   memset(&empty_args, 0, sizeof(empty_args));
   empty_args.Version = D3D12_RSIG_VERSION_1_2;
   empty_args.pRootSignature_1_2 = &empty_rs;
   empty_args.NodeMask = 1;
   empty_mem = create_rs(&empty_args);
}

static void
expect_word(UINT index, UINT offset, UINT dwords)
{
   const struct d3d12_rsig_parameter *param;

   param = d3d12_root_signature_parameter(rs_of(mix_mem), index);
   CHECK(param != NULL);
   CHECK(param != NULL && param->push_constant_offset == offset);
   CHECK(param != NULL && param->dwords == dwords);
}

static const uint32_t k_zero_push[D3D12_RSIG_MAX_DWORDS];

static int
push_matches(const uint32_t *expect)
{
   return memcmp(state.push, expect, sizeof(state.push)) == 0;
}

/* 五种类型交错。每个设置只改自己的推常量字或表句柄。 */
static void
case_interleaved(void)
{
   const uint32_t many[3] = {0x10u, 0x11u, 0x12u};
   D3D12DDI_GPU_DESCRIPTOR_HANDLE gpu;
   D3D12DDI_GPU_DESCRIPTOR_HANDLE second;
   uint32_t expect[D3D12_RSIG_MAX_DWORDS];
   struct d3d12_root_signature_layout layout;
   UINT i;
   int seen[5];

   prepare();
   CHECK((unsigned)D3D12DDI_HT_DESCRIPTOR_HEAP == 24);
   CHECK((unsigned)D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE == 0);
   CHECK((unsigned)D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS == 1);
   CHECK((unsigned)D3D12DDI_ROOT_PARAMETER_TYPE_CBV == 2);
   CHECK((unsigned)D3D12DDI_ROOT_PARAMETER_TYPE_SRV == 3);
   CHECK((unsigned)D3D12DDI_ROOT_PARAMETER_TYPE_UAV == 4);

   use_rs(mix_mem);
   CHECK(state.signature == rs_of(mix_mem));
   CHECK(state.dirty == (D3D12_ROOT_DIRTY_PUSH | D3D12_ROOT_DIRTY_TABLES));
   d3d12_root_signature_get_layout(rs_of(mix_mem), &layout);
   CHECK(layout.version == D3D12_RSIG_VERSION_1_2);
   CHECK(layout.node_mask == 1);
   CHECK(layout.flags == D3D12DDI_ROOT_SIGNATURE_FLAG_NONE);
   CHECK(layout.num_parameters == MIX_PARAMS);
   CHECK(layout.push_constant_dwords == 13);

   expect_word(0, 0, 2);
   expect_word(2, 2, 2);
   expect_word(4, 4, 2);
   expect_word(1, 6, 4);
   expect_word(5, 10, 1);
   expect_word(3, 11, 1);
   expect_word(6, 12, 1);

   memset(seen, 0, sizeof(seen));
   for (i = 0; i < MIX_PARAMS; i++) {
      const struct d3d12_rsig_parameter *param;

      param = d3d12_root_signature_parameter(rs_of(mix_mem), i);
      CHECK(param != NULL);
      if (param != NULL && (unsigned)param->type < 5)
         seen[param->type] = 1;
   }
   CHECK(seen[0] && seen[1] && seen[2] && seen[3] && seen[4]);

   state.dirty = 0;
   d3d12_cmd_set_compute_root_constant_buffer_view(
      &heaps, &state, 0, 0x1122334455667788ull);
   d3d12_cmd_set_compute_root_shader_resource_view(&heaps, &state, 2, 0x100ull);
   d3d12_cmd_set_compute_root_unordered_access_view(&heaps, &state, 4,
                                                    0x200000001ull);
   d3d12_cmd_set_compute_root_32bit_constants(&heaps, &state, 1, 3, many, 0);
   d3d12_cmd_set_compute_root_32bit_constant(&heaps, &state, 1, 0xA1u, 3);
   d3d12_cmd_set_compute_root_32bit_constant(&heaps, &state, 5, 0xB2u, 0);

   gpu = d3d12_descriptor_heap_gpu_start(make_device(), heap_handle(cbv_a));
   CHECK(gpu.ptr != 0);
   second = gpu;
   second.ptr += 64ull;
   d3d12_cmd_set_compute_root_descriptor_table(&heaps, &state, 3, gpu);
   d3d12_cmd_set_compute_root_descriptor_table(&heaps, &state, 6, second);

   memset(expect, 0, sizeof(expect));
   expect[0] = 0x55667788u;
   expect[1] = 0x11223344u;
   expect[2] = 0x100u;
   expect[4] = 0x1u;
   expect[5] = 0x2u;
   expect[6] = 0x10u;
   expect[7] = 0x11u;
   expect[8] = 0x12u;
   expect[9] = 0xA1u;
   expect[10] = 0xB2u;
   CHECK(push_matches(expect));
   CHECK(state.table_handle[3] == gpu.ptr);
   CHECK(state.table_handle[6] == second.ptr);
   for (i = 0; i < D3D12_RSIG_MAX_PARAMETERS; i++) {
      if (i != 3 && i != 6)
         CHECK(state.table_handle[i] == 0);
   }
   CHECK(state.dirty == (D3D12_ROOT_DIRTY_PUSH | D3D12_ROOT_DIRTY_TABLES));
   /* 表的推常量字留到上传再写。 */
   CHECK(state.push[11] == 0);
   CHECK(state.push[12] == 0);

   /* 地址 0 写入两个 0 字，并标脏。 */
   state.dirty = 0;
   d3d12_cmd_set_compute_root_constant_buffer_view(&heaps, &state, 0, 0);
   CHECK(state.push[0] == 0 && state.push[1] == 0);
   CHECK(state.dirty == D3D12_ROOT_DIRTY_PUSH);
}

static void
case_same_and_switch(void)
{
   struct d3d12_root_state saved;
   D3D12DDI_HROOTSIGNATURE h;

   prepare();
   use_rs(mix_mem);
   state.dirty = 0;
   d3d12_cmd_set_compute_root_32bit_constant(&heaps, &state, 1, 0x11111111u, 0);
   CHECK(state.push[6] == 0x11111111u);
   saved = state;
   use_rs(mix_mem);
   CHECK(memcmp(&state, &saved, sizeof(state)) == 0);

   use_rs(cbv_mem);
   CHECK(state.signature == rs_of(cbv_mem));
   CHECK(push_matches(k_zero_push));
   CHECK(state.table_handle[3] == 0);
   CHECK(state.dirty == (D3D12_ROOT_DIRTY_PUSH | D3D12_ROOT_DIRTY_TABLES));
   d3d12_cmd_set_compute_root_constant_buffer_view(
      &heaps, &state, 0, 0x99ull);
   CHECK(state.push[0] == 0x99u);
   CHECK(state.push[1] == 0);
   CHECK(state.push[6] == 0);

   memset(&h, 0, sizeof(h));
   use_rs(NULL);
   CHECK(state.signature == NULL);
   CHECK(state.push[0] == 0);
   CHECK(state.dirty == (D3D12_ROOT_DIRTY_PUSH | D3D12_ROOT_DIRTY_TABLES));

   /* 已经是空根签名时再设空句柄，已有的字与脏标记保持原样。 */
   state.dirty = 0;
   state.push[0] = 0x22u;
   d3d12_cmd_set_compute_root_signature(&heaps, &state, h);
   CHECK(state.signature == NULL);
   CHECK(state.push[0] == 0x22u);
   CHECK(state.dirty == 0);
}

static void
case_empty_signature(void)
{
   struct d3d12_root_signature_layout layout;

   prepare();
   use_rs(empty_mem);
   d3d12_root_signature_get_layout(rs_of(empty_mem), &layout);
   CHECK(layout.version == D3D12_RSIG_VERSION_1_2);
   CHECK(layout.num_parameters == 0);
   CHECK(layout.flags == 0);
   CHECK(layout.node_mask == 1);
   CHECK(layout.push_constant_dwords == 0);
   state.push[0] = 0x5u;
   d3d12_cmd_set_compute_root_32bit_constant(&heaps, &state, 0, 0x6u, 0);
   CHECK(state.push[0] == 0x5u);
   CHECK(sink_contains("RootParameterIndex 0 is outside num_parameters 0"));
}

static void
case_reject_parameter(void)
{
   uint32_t blob[2] = {0x1u, 0x2u};
   struct d3d12_root_state saved;
   D3D12DDI_GPU_DESCRIPTOR_HANDLE table;

   prepare();
   use_rs(mix_mem);
   state.dirty = 0;
   d3d12_cmd_set_compute_root_32bit_constant(&heaps, &state, 1, 0x44u, 0);
   saved = state;

   d3d12_cmd_set_compute_root_32bit_constant(&heaps, &state, MIX_PARAMS, 1u, 0);
   CHECK(memcmp(&state, &saved, sizeof(state)) == 0);
   CHECK(sink_contains("RootParameterIndex 7 is outside num_parameters 7"));

   sink_reset();
   memset(&table, 0, sizeof(table));
   d3d12_cmd_set_compute_root_descriptor_table(&heaps, &state, 0xFFFFFFFFu,
                                               table);
   CHECK(memcmp(&state, &saved, sizeof(state)) == 0);
   CHECK(sink_contains("RootParameterIndex 4294967295 is outside num_parameters 7"));

   sink_reset();
   d3d12_cmd_set_compute_root_32bit_constant(&heaps, &state, 0, 1u, 0);
   CHECK(memcmp(&state, &saved, sizeof(state)) == 0);
   CHECK(sink_contains("type CBV (2), this entry requires 32BIT_CONSTANTS"));

   sink_reset();
   table.ptr = 0x40;
   d3d12_cmd_set_compute_root_descriptor_table(&heaps, &state, 1, table);
   CHECK(memcmp(&state, &saved, sizeof(state)) == 0);
   CHECK(sink_contains("type 32BIT_CONSTANTS (1), this entry requires "
                       "DESCRIPTOR_TABLE"));

   sink_reset();
   d3d12_cmd_set_compute_root_constant_buffer_view(&heaps, &state, 2, 0x8ull);
   CHECK(memcmp(&state, &saved, sizeof(state)) == 0);
   CHECK(sink_contains("type SRV (3), this entry requires CBV"));

   sink_reset();
   d3d12_cmd_set_compute_root_shader_resource_view(&heaps, &state, 4, 0x8ull);
   CHECK(memcmp(&state, &saved, sizeof(state)) == 0);
   CHECK(sink_contains("type UAV (4), this entry requires SRV"));

   sink_reset();
   d3d12_cmd_set_compute_root_unordered_access_view(&heaps, &state, 0, 0x8ull);
   CHECK(memcmp(&state, &saved, sizeof(state)) == 0);
   CHECK(sink_contains("type CBV (2), this entry requires UAV"));

   sink_reset();
   d3d12_cmd_set_compute_root_32bit_constant(&heaps, &state, 1, 0x7u, 4);
   CHECK(memcmp(&state, &saved, sizeof(state)) == 0);
   CHECK(sink_contains("DestOffsetIn32BitValues 4 plus count 1 exceeds "
                       "Num32BitValues 4"));

   sink_reset();
   d3d12_cmd_set_compute_root_32bit_constants(&heaps, &state, 1, 2, blob, 3);
   CHECK(memcmp(&state, &saved, sizeof(state)) == 0);
   CHECK(sink_contains("DestOffsetIn32BitValues 3 plus count 2 exceeds "
                       "Num32BitValues 4"));

   sink_reset();
   d3d12_cmd_set_compute_root_32bit_constants(&heaps, &state, 1, 2, NULL, 0);
   CHECK(memcmp(&state, &saved, sizeof(state)) == 0);
   CHECK(sink_contains("Num32BitValuesToSet 2 but pSrcData is NULL"));

   /* 个数为 0：不读源指针，不改字，不标脏。偏移等于个数时仍然合法。 */
   sink_reset();
   state.dirty = 0;
   d3d12_cmd_set_compute_root_32bit_constants(&heaps, &state, 1, 0, NULL, 4);
   CHECK(state.push[6] == 0x44u);
   CHECK(state.dirty == 0);
   CHECK(!sink_contains("this call is ignored"));

   d3d12_cmd_set_compute_root_32bit_constant(&heaps, &state, 1, 0x55u, 3);
   CHECK(state.push[9] == 0x55u);
   CHECK(state.push[6] == 0x44u);
   CHECK(state.dirty == D3D12_ROOT_DIRTY_PUSH);

   sink_reset();
   d3d12_cmd_root_reset(&heaps, &state);
   d3d12_cmd_set_compute_root_32bit_constant(&heaps, &state, 0, 1u, 0);
   CHECK(state.push[0] == 0);
   CHECK(sink_contains("root signature is NULL"));

   sink_reset();
   heaps.generation = 7;
   d3d12_cmd_set_compute_root_32bit_constant(NULL, &state, 0, 1u, 0);
   CHECK(heaps.generation == 7);
   CHECK(sink_contains("a state pointer is NULL"));
   heaps.generation = 0;
}

static void
case_table_and_heaps(void)
{
   D3D12DDI_GPU_DESCRIPTOR_HANDLE gpu;
   D3D12DDI_HDESCRIPTORHEAP list[2];
   uint64_t handle;
   uint64_t gen_a;
   uint64_t gen_b;

   prepare();
   use_rs(mix_mem);
   gpu = d3d12_descriptor_heap_gpu_start(make_device(), heap_handle(cbv_a));
   CHECK(gpu.ptr != 0);
   handle = gpu.ptr;

   list[0] = heap_handle(cbv_a);
   d3d12_cmd_set_descriptor_heaps(&heaps, &state, 1, list);
   d3d12_cmd_set_compute_root_descriptor_table(&heaps, &state, 3, gpu);
   CHECK(heaps.cbv_srv_uav == as_heap(cbv_a));
   CHECK(heaps.sampler == NULL);
   CHECK(heaps.generation == 1);
   CHECK(state.table_handle[3] == handle);
   CHECK(state.push[11] == 0);
   gen_a = heaps.generation;

   d3d12_cmd_root_reset(&heaps, &state);
   use_rs(mix_mem);
   d3d12_cmd_set_compute_root_descriptor_table(&heaps, &state, 3, gpu);
   d3d12_cmd_set_descriptor_heaps(&heaps, &state, 1, list);
   CHECK(heaps.cbv_srv_uav == as_heap(cbv_a));
   CHECK(state.table_handle[3] == handle);
   CHECK(state.push[11] == 0);
   gen_b = heaps.generation;
   CHECK(gen_a == gen_b);

   /* 再设同一块堆，代数不加。只设采样器时，视图堆保持原样。 */
   d3d12_cmd_set_descriptor_heaps(&heaps, &state, 1, list);
   CHECK(heaps.generation == gen_b);
   list[0] = heap_handle(samp);
   d3d12_cmd_set_descriptor_heaps(&heaps, &state, 1, list);
   CHECK(heaps.cbv_srv_uav == as_heap(cbv_a));
   CHECK(heaps.sampler == as_heap(samp));
   CHECK(heaps.generation == gen_b + 1);
   CHECK(state.table_handle[3] == handle);
}

static void
case_duplicate_and_zero(void)
{
   D3D12DDI_HDESCRIPTORHEAP list[3];
   D3D12DDI_HDESCRIPTORHEAP bad;
   char kept[96];
   char earlier[96];
   uint64_t gen;

   prepare();
   list[0] = heap_handle(cbv_a);
   d3d12_cmd_set_descriptor_heaps(&heaps, &state, 1, list);
   CHECK(heaps.generation == 1);
   CHECK(heaps.cbv_srv_uav == as_heap(cbv_a));

   list[0] = heap_handle(cbv_a);
   list[1] = heap_handle(cbv_b);
   d3d12_cmd_set_descriptor_heaps(&heaps, &state, 2, list);
   CHECK(heaps.cbv_srv_uav == as_heap(cbv_b));
   CHECK(heaps.sampler == NULL);
   CHECK(heaps.generation == 2);
   /* 该类型第一次：整行里有留下的堆与更早的堆。 */
   snprintf(kept, sizeof(kept), "heap %p is kept", (void *)as_heap(cbv_b));
   snprintf(earlier, sizeof(earlier), "earlier heap %p is not used",
            (void *)as_heap(cbv_a));
   CHECK(sink_contains("type CBV_SRV_UAV count 2"));
   CHECK(sink_contains(kept));
   CHECK(sink_contains(earlier));

   gen = heaps.generation;
   memset(&bad, 0, sizeof(bad));
   d3d12_cmd_set_descriptor_heaps(&heaps, &state, 0, NULL);
   d3d12_cmd_set_descriptor_heaps(&heaps, &state, 0, &bad);
   CHECK(heaps.cbv_srv_uav == as_heap(cbv_b));
   CHECK(heaps.generation == gen);

   /* 列表里没有出现的那一类保持原样。后一个与当前相同则代数不加。 */
   list[0] = heap_handle(samp);
   d3d12_cmd_set_descriptor_heaps(&heaps, &state, 1, list);
   CHECK(heaps.sampler == as_heap(samp));
   CHECK(heaps.cbv_srv_uav == as_heap(cbv_b));
   /* 第二次同类不再写整行。这里只清缓冲，计数还在。 */
   sink_clear();
   list[0] = heap_handle(cbv_a);
   list[1] = heap_handle(cbv_b);
   d3d12_cmd_set_descriptor_heaps(&heaps, &state, 2, list);
   CHECK(heaps.cbv_srv_uav == as_heap(cbv_b));
   CHECK(heaps.generation == gen + 1);
   CHECK(!sink_contains("is kept"));
   CHECK(!sink_contains("type CBV_SRV_UAV count"));
   d3d12_log_summary("duplicate heaps");
   CHECK(sink_contains("d3d12_cmd_root_note_duplicate:CBV_SRV_UAV x2"));

   /* 采样器另记第一次，不与上面的 CBV/SRV/UAV 共用计数。 */
   sink_clear();
   list[0] = heap_handle(samp);
   list[1] = heap_handle(samp);
   d3d12_cmd_set_descriptor_heaps(&heaps, &state, 2, list);
   CHECK(heaps.sampler == as_heap(samp));
   CHECK(heaps.cbv_srv_uav == as_heap(cbv_b));
   CHECK(heaps.generation == gen + 1);
   CHECK(sink_contains("type SAMPLER count 2"));
   CHECK(sink_contains("is kept"));

   sink_clear();
   d3d12_cmd_set_descriptor_heaps(&heaps, &state, 2, list);
   CHECK(heaps.sampler == as_heap(samp));
   CHECK(heaps.generation == gen + 1);
   CHECK(!sink_contains("is kept"));
   CHECK(!sink_contains("type SAMPLER count"));
   d3d12_log_summary("duplicate heaps");
   CHECK(sink_contains("d3d12_cmd_root_note_duplicate:SAMPLER x2"));
}

static void
case_reject_heaps(void)
{
   D3D12DDI_HDESCRIPTORHEAP list[2];
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 desc;
   unsigned char *gone = NULL;
   struct d3d12_root_heaps saved;
   D3D12DDI_HDESCRIPTORHEAP h;

   prepare();
   list[0] = heap_handle(cbv_a);
   d3d12_cmd_set_descriptor_heaps(&heaps, &state, 1, list);
   saved = heaps;

   d3d12_cmd_set_descriptor_heaps(&heaps, &state, 2, NULL);
   CHECK(memcmp(&heaps, &saved, sizeof(heaps)) == 0);
   CHECK(sink_contains("NumDescriptorHeaps 2 but pDescriptorHeaps is NULL"));

   sink_reset();
   memset(&list[0], 0, sizeof(list[0]));
   list[1] = heap_handle(samp);
   d3d12_cmd_set_descriptor_heaps(&heaps, &state, 2, list);
   CHECK(memcmp(&heaps, &saved, sizeof(heaps)) == 0);
   CHECK(heaps.sampler == NULL);
   CHECK(sink_contains("has not been created"));

   desc = make_desc(D3D12DDI_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 1,
                    D3D12DDI_DESCRIPTOR_HEAP_FLAG_CPU_VISIBLE, 1);
   CHECK(create_heap(&desc, &gone) == S_OK);
   h = heap_handle(gone);
   d3d12_descriptor_heap_destroy(make_device(), h);
   sink_reset();
   list[0] = h;
   d3d12_cmd_set_descriptor_heaps(&heaps, &state, 1, list);
   CHECK(memcmp(&heaps, &saved, sizeof(heaps)) == 0);
   CHECK(sink_contains("has not been created"));
   free(gone);

   sink_reset();
   list[0] = heap_handle(cpu_cbv);
   d3d12_cmd_set_descriptor_heaps(&heaps, &state, 1, list);
   CHECK(memcmp(&heaps, &saved, sizeof(heaps)) == 0);
   CHECK(sink_contains("is not shader visible"));

   sink_reset();
   list[0] = heap_handle(cpu_rtv);
   d3d12_cmd_set_descriptor_heaps(&heaps, &state, 1, list);
   CHECK(memcmp(&heaps, &saved, sizeof(heaps)) == 0);
   CHECK(sink_contains("type RTV (2) is not CBV_SRV_UAV or SAMPLER"));

   sink_reset();
   list[0] = heap_handle(cpu_dsv);
   d3d12_cmd_set_descriptor_heaps(&heaps, &state, 1, list);
   CHECK(memcmp(&heaps, &saved, sizeof(heaps)) == 0);
   CHECK(sink_contains("type DSV (3) is not CBV_SRV_UAV or SAMPLER"));

   /* 列表后部不合法时，前面的堆也不写入。 */
   sink_reset();
   list[0] = heap_handle(samp);
   list[1] = heap_handle(cpu_rtv);
   d3d12_cmd_set_descriptor_heaps(&heaps, &state, 2, list);
   CHECK(memcmp(&heaps, &saved, sizeof(heaps)) == 0);
   CHECK(heaps.sampler == NULL);
}

static void
case_clear_reset_invalidate(void)
{
   D3D12DDI_HDESCRIPTORHEAP list[1];
   D3D12DDI_GPU_DESCRIPTOR_HANDLE gpu;
   const struct d3d12_root_signature *sig;
   struct d3d12_descriptor_heap *cbv;
   uint64_t gen;
   uint32_t word;

   prepare();
   use_rs(mix_mem);
   list[0] = heap_handle(cbv_a);
   d3d12_cmd_set_descriptor_heaps(&heaps, &state, 1, list);
   d3d12_cmd_set_compute_root_32bit_constant(&heaps, &state, 1, 0x77u, 0);
   gpu = d3d12_descriptor_heap_gpu_start(make_device(), heap_handle(cbv_a));
   d3d12_cmd_set_compute_root_descriptor_table(&heaps, &state, 3, gpu);
   state.uploaded_generation = heaps.generation;
   state.dirty = 0;
   sig = state.signature;
   cbv = heaps.cbv_srv_uav;
   gen = heaps.generation;
   word = state.push[6];
   CHECK(word == 0x77u);
   CHECK(state.table_handle[3] == gpu.ptr);

   d3d12_cmd_clear_root_arguments(&heaps, &state);
   CHECK(state.signature == sig);
   CHECK(heaps.cbv_srv_uav == cbv);
   CHECK(heaps.sampler == NULL);
   CHECK(heaps.generation == gen);
   CHECK(state.uploaded_generation == gen);
   CHECK(state.push[6] == 0);
   CHECK(state.table_handle[3] == 0);
   CHECK(state.dirty == (D3D12_ROOT_DIRTY_PUSH | D3D12_ROOT_DIRTY_TABLES));

   d3d12_cmd_set_compute_root_32bit_constant(&heaps, &state, 1, 0x88u, 0);
   state.uploaded_generation = heaps.generation;
   state.dirty = 0;
   d3d12_cmd_root_invalidate(&heaps, &state);
   CHECK(state.push[6] == 0x88u);
   CHECK(state.signature == sig);
   CHECK(heaps.cbv_srv_uav == cbv);
   CHECK(heaps.generation == gen);
   CHECK(state.dirty == (D3D12_ROOT_DIRTY_PUSH | D3D12_ROOT_DIRTY_TABLES));
   CHECK(state.uploaded_generation == D3D12_ROOT_GENERATION_INVALID);

   d3d12_cmd_root_reset(&heaps, &state);
   CHECK(state.signature == NULL);
   CHECK(heaps.cbv_srv_uav == NULL);
   CHECK(heaps.sampler == NULL);
   CHECK(heaps.generation == 0);
   CHECK(state.uploaded_generation == 0);
   CHECK(state.dirty == 0);
   CHECK(state.push[6] == 0);
   CHECK(state.table_handle[3] == 0);

   d3d12_cmd_root_invalidate(&heaps, &state);
   CHECK(state.dirty == (D3D12_ROOT_DIRTY_PUSH | D3D12_ROOT_DIRTY_TABLES));
   CHECK(state.uploaded_generation == D3D12_ROOT_GENERATION_INVALID);
   CHECK(state.signature == NULL);
   CHECK(heaps.generation == 0);
}

static void
set_both_heaps(unsigned char *cbv)
{
   D3D12DDI_HDESCRIPTORHEAP list[2];

   list[0] = heap_handle(cbv);
   list[1] = heap_handle(samp);
   d3d12_cmd_set_descriptor_heaps(&heaps, &state, 2, list);
}

static D3D12DDI_GPU_DESCRIPTOR_HANDLE
gpu_at(unsigned char *mem, uint64_t index)
{
   D3D12DDI_GPU_DESCRIPTOR_HANDLE gpu;

   gpu = d3d12_descriptor_heap_gpu_start(make_device(), heap_handle(mem));
   gpu.ptr += index * 64ull;
   return gpu;
}

static void
expect_bound_sets_stages(const struct d3d12_fake_backend_bind_call *rec,
                         uint32_t stages, unsigned char *cbv,
                         unsigned char *sampler)
{
   void *cbv_sets[3];
   void *samp_sets[3];

   memset(cbv_sets, 0, sizeof(cbv_sets));
   memset(samp_sets, 0, sizeof(samp_sets));
   if (cbv != NULL)
      d3d12_descriptor_heap_sets(as_heap(cbv), cbv_sets);
   if (sampler != NULL)
      d3d12_descriptor_heap_sets(as_heap(sampler), samp_sets);
   CHECK(rec != NULL);
   if (rec == NULL)
      return;
   CHECK(rec->stages == stages);
   CHECK(rec->sets[0] == cbv_sets[0]);
   CHECK(rec->sets[1] == samp_sets[1]);
   CHECK(rec->sets[2] == cbv_sets[2]);
   /* 第 3 套是根签名的静态采样器集合。用到本函数的用例的根签名都没有静态
    * 采样器，两个绑定点交空；带静态采样器的根签名见 case_static_sampler_set。 */
   CHECK(rec->sets[3] == NULL);
}

static void
expect_bound_sets(const struct d3d12_fake_backend_bind_call *rec,
                  unsigned char *cbv, unsigned char *sampler)
{
   expect_bound_sets_stages(rec, APPLY_STAGE_COMPUTE, cbv, sampler);
}

/* 第一次绑定四套（根签名没有静态采样器，第 3 套为空）并推满 13 个双字。不变时不再调用。只改根常量
 * 时只推。换堆时重绑，并按新堆的起点重算表偏移。作废之后绑定与推常量都再做
 * 一次。 */
static void
case_apply_sequence(void)
{
   struct d3d12_root_signature_layout layout;
   D3D12DDI_GPU_DESCRIPTOR_HANDLE cbv_handle;
   D3D12DDI_GPU_DESCRIPTOR_HANDLE samp_handle;
   D3D12DDI_GPU_DESCRIPTOR_HANDLE next_cbv;
   D3D12DDI_HDESCRIPTORHEAP only_cbv[1];
   const struct d3d12_fake_backend_bind_call *bind;
   const struct d3d12_fake_backend_bind_call *push;
   void *cbv_sets[3];
   void *samp_sets[3];
   uint64_t gen;
   uint32_t kept;
   uint32_t idx;

   prepare();
   use_rs(mix_mem);
   set_both_heaps(cbv_a);
   d3d12_cmd_set_compute_root_32bit_constant(&heaps, &state, 1, 0x11111111u, 0);
   d3d12_cmd_set_compute_root_32bit_constant(&heaps, &state, 5, 0xB2u, 0);
   cbv_handle = gpu_at(cbv_a, 1);
   samp_handle = gpu_at(samp, 1);
   CHECK(cbv_handle.ptr != 0);
   CHECK(samp_handle.ptr != cbv_handle.ptr);
   d3d12_cmd_set_compute_root_descriptor_table(&heaps, &state, 3, cbv_handle);
   d3d12_cmd_set_compute_root_descriptor_table(&heaps, &state, 6, samp_handle);
   CHECK(state.push[11] == 0);
   CHECK(state.push[12] == 0);
   d3d12_root_signature_get_layout(rs_of(mix_mem), &layout);
   CHECK(layout.push_constant_dwords == 13);

   bind_mark_now();
   CHECK(apply(apply_cmd()) == S_OK);
   CHECK(bind_count_since("bind:cmd_bind_heap_sets") == 1);
   CHECK(bind_count_since("bind:cmd_push_root") == 1);
   bind = bind_last_since("bind:cmd_bind_heap_sets");
   push = bind_last_since("bind:cmd_push_root");
   expect_bound_sets(bind, cbv_a, samp);
   CHECK(push != NULL && push->dwords == layout.push_constant_dwords);
   CHECK(push != NULL && push->stages == APPLY_STAGE_COMPUTE);
   d3d12_descriptor_heap_sets(as_heap(cbv_a), cbv_sets);
   d3d12_descriptor_heap_sets(as_heap(samp), samp_sets);
   CHECK(cbv_sets[0] != NULL);
   CHECK(samp_sets[1] != NULL);
   CHECK(cbv_sets[2] != NULL);
   CHECK(state.push[6] == 0x11111111u);
   CHECK(state.push[10] == 0xB2u);
   CHECK(state.push[11] == 1);
   CHECK(state.push[12] == 1);
   CHECK(state.dirty == 0);
   CHECK(state.uploaded_generation == heaps.generation);

   bind_mark_now();
   CHECK(apply(apply_cmd()) == S_OK);
   CHECK(bind_count_since("bind:cmd_bind_heap_sets") == 0);
   CHECK(bind_count_since("bind:cmd_push_root") == 0);

   d3d12_cmd_set_compute_root_32bit_constant(&heaps, &state, 5, 0xC3u, 0);
   CHECK((state.dirty & D3D12_ROOT_DIRTY_PUSH) != 0);
   bind_mark_now();
   CHECK(apply(apply_cmd()) == S_OK);
   CHECK(bind_count_since("bind:cmd_bind_heap_sets") == 0);
   CHECK(bind_count_since("bind:cmd_push_root") == 1);
   push = bind_last_since("bind:cmd_push_root");
   CHECK(push != NULL && push->dwords == 13);
   CHECK(state.push[10] == 0xC3u);
   CHECK(state.push[11] == 1);
   CHECK(state.push[12] == 1);
   CHECK(state.dirty == 0);

   gen = heaps.generation;
   only_cbv[0] = heap_handle(cbv_b);
   d3d12_cmd_set_descriptor_heaps(&heaps, &state, 1, only_cbv);
   CHECK(heaps.cbv_srv_uav == as_heap(cbv_b));
   CHECK(heaps.sampler == as_heap(samp));
   CHECK(heaps.generation == gen + 1);
   next_cbv = gpu_at(cbv_b, 2);
   d3d12_cmd_set_compute_root_descriptor_table(&heaps, &state, 3, next_cbv);
   bind_mark_now();
   CHECK(apply(apply_cmd()) == S_OK);
   CHECK(bind_count_since("bind:cmd_bind_heap_sets") == 1);
   CHECK(bind_count_since("bind:cmd_push_root") == 1);
   expect_bound_sets(bind_last_since("bind:cmd_bind_heap_sets"), cbv_b, samp);
   CHECK(state.push[11] == 2);
   CHECK(state.push[12] == 1);
   CHECK(state.push[10] == 0xC3u);
   idx = 99;
   CHECK(d3d12_descriptor_heap_gpu_index(as_heap(samp), samp_handle, &idx));
   CHECK(idx == 1);
   CHECK(!d3d12_descriptor_heap_gpu_index(as_heap(cbv_b), samp_handle, &idx));
   CHECK(state.dirty == 0);
   CHECK(state.uploaded_generation == heaps.generation);

   kept = state.push[11];
   d3d12_cmd_root_invalidate(&heaps, &state);
   CHECK(state.uploaded_generation == D3D12_ROOT_GENERATION_INVALID);
   bind_mark_now();
   CHECK(apply(apply_cmd()) == S_OK);
   CHECK(bind_count_since("bind:cmd_bind_heap_sets") == 1);
   CHECK(bind_count_since("bind:cmd_push_root") == 1);
   push = bind_last_since("bind:cmd_push_root");
   CHECK(push != NULL && push->dwords == 13);
   CHECK(state.push[11] == kept);
   CHECK(state.push[12] == 1);
   CHECK(state.dirty == 0);
   CHECK(state.uploaded_generation == heaps.generation);
}

/* 坏句柄写成偏移 0，推常量仍然上传。不是 64 的倍数与越过堆尾共用一个原因：
 * 第一次写整行，第二次只计数。 */
static void
case_apply_bad_handle(void)
{
   D3D12DDI_GPU_DESCRIPTOR_HANDLE bad;
   D3D12DDI_GPU_DESCRIPTOR_HANDLE samp_handle;

   prepare();
   use_rs(mix_mem);
   set_both_heaps(cbv_a);
   d3d12_cmd_set_compute_root_32bit_constant(&heaps, &state, 1, 0x42u, 0);
   d3d12_cmd_set_compute_root_descriptor_table(&heaps, &state, 3, gpu_at(cbv_a, 1));
   samp_handle = gpu_at(samp, 1);
   d3d12_cmd_set_compute_root_descriptor_table(&heaps, &state, 6, samp_handle);
   CHECK(apply(apply_cmd()) == S_OK);
   CHECK(state.push[11] == 1);
   CHECK(state.push[12] == 1);

   sink_reset();
   bad = gpu_at(cbv_a, 0);
   bad.ptr += 32ull;
   d3d12_cmd_set_compute_root_descriptor_table(&heaps, &state, 3, bad);
   bind_mark_now();
   CHECK(apply(apply_cmd()) == S_OK);
   CHECK(bind_count_since("bind:cmd_bind_heap_sets") == 0);
   CHECK(bind_count_since("bind:cmd_push_root") == 1);
   CHECK(state.push[11] == 0);
   CHECK(state.push[12] == 1);
   CHECK(state.push[6] == 0x42u);
   CHECK(sink_contains("parameter 3"));
   CHECK(sink_contains("offset written as 0, upload continues"));
   CHECK(state.dirty == 0);

   sink_clear();
   bad = gpu_at(cbv_a, 4);
   d3d12_cmd_set_compute_root_descriptor_table(&heaps, &state, 3, bad);
   bind_mark_now();
   CHECK(apply(apply_cmd()) == S_OK);
   CHECK(bind_count_since("bind:cmd_push_root") == 0);
   CHECK(state.push[11] == 0);
   CHECK(state.push[12] == 1);
   CHECK(!sink_contains("offset written as 0"));
   d3d12_log_summary("bad table handle");
   CHECK(sink_contains("d3d12_root_apply_compute:bad table handle x2"));
}

/* 开发板实测的 tex_minlod（探针 -tex）：根签名 1.2 版、3 个参数，都是描述符
 * 表、可见性 ALL，第 0 个两条 SRV、第 1 个一条 UAV、第 2 个一条采样器，推常量
 * 3 个双字（开发板行 "push-constant dwords=3/64"）。堆是 12 条的着色器可见
 * CBV/SRV/UAV 堆与 2 条的采样器堆，Flags 都是 0x3。四轮各设三张表再上传：SRV
 * 表从第 r*3 条起、UAV 表在第 r*3+2 条、采样器表依次是第 0、0、1、1 条，句柄由
 * 堆的 GPU 起点加下标乘 64 得出，与探针的算法相同。每轮推出的三个字就是这三
 * 个下标，不写偏移改 0 的原因行。开发板实测写出 "table
 * handle 0x0 heap ... gpu start 0x0 descriptors 12, offset written as 0"，四轮推出
 * 的字都是 0（派发行的推常量散列四轮相同，x64 四轮各不相同），读回全为 0。 */
static void
case_apply_board_minlod(void)
{
   static const uint32_t sampler_at[4] = {0u, 0u, 1u, 1u};
   D3D12DDI_DESCRIPTOR_RANGE_0013 ranges[3];
   D3D12DDI_ROOT_PARAMETER_0013 params[3];
   D3D12DDI_ROOT_SIGNATURE_0100 rs;
   D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100 args;
   struct d3d12_root_signature_layout layout;
   D3D12DDI_HDESCRIPTORHEAP list[2];
   unsigned char *rs_mem;
   unsigned char *view;
   unsigned char *sampler;
   unsigned i;
   unsigned r;

   prepare();
   memset(ranges, 0, sizeof(ranges));
   ranges[0].RangeType = D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV;
   ranges[0].NumDescriptors = 2;
   ranges[1].RangeType = D3D12DDI_DESCRIPTOR_RANGE_TYPE_UAV;
   ranges[1].NumDescriptors = 1;
   ranges[2].RangeType = D3D12DDI_DESCRIPTOR_RANGE_TYPE_SAMPLER;
   ranges[2].NumDescriptors = 1;
   memset(params, 0, sizeof(params));
   for (i = 0; i < 3u; i++) {
      ranges[i].OffsetInDescriptorsFromTableStart = D3D12_RSIG_APPEND;
      params[i].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
      params[i].DescriptorTable.NumDescriptorRanges = 1;
      params[i].DescriptorTable.pDescriptorRanges = &ranges[i];
      params[i].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   }
   memset(&rs, 0, sizeof(rs));
   rs.NumParameters = 3;
   rs.pRootParameters = params;
   memset(&args, 0, sizeof(args));
   args.Version = D3D12_RSIG_VERSION_1_2;
   args.pRootSignature_1_2 = &rs;
   args.NodeMask = 1;
   rs_mem = create_rs(&args);
   view = create_one(D3D12DDI_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 12, 3);
   sampler = create_one(D3D12DDI_DESCRIPTOR_HEAP_TYPE_SAMPLER, 2, 3);
   if (rs_mem == NULL || view == NULL || sampler == NULL)
      goto done;
   d3d12_root_signature_get_layout(rs_of(rs_mem), &layout);
   CHECK(layout.push_constant_dwords == 3);

   use_rs(rs_mem);
   list[0] = heap_handle(view);
   list[1] = heap_handle(sampler);
   d3d12_cmd_set_descriptor_heaps(&heaps, &state, 2, list);
   for (r = 0; r < 4u; r++) {
      d3d12_cmd_set_compute_root_descriptor_table(&heaps, &state, 0,
                                                  gpu_at(view, r * 3u));
      d3d12_cmd_set_compute_root_descriptor_table(&heaps, &state, 1,
                                                  gpu_at(view, r * 3u + 2u));
      d3d12_cmd_set_compute_root_descriptor_table(
         &heaps, &state, 2, gpu_at(sampler, sampler_at[r]));
      CHECK(apply(apply_cmd()) == S_OK);
      CHECK(state.push[0] == r * 3u);
      CHECK(state.push[1] == r * 3u + 2u);
      CHECK(state.push[2] == sampler_at[r]);
   }
   CHECK(!sink_contains("offset written as 0"));

done:
   d3d12_cmd_root_reset(&heaps, &state);
   destroy_heap(sampler);
   destroy_heap(view);
   destroy_rs(rs_mem);
}

/* 没有 CBV/SRV/UAV 堆时，视图表的偏移写成 0，采样器表仍取采样器堆。未设置的
 * 两套以空指针绑定。 */
static void
case_apply_no_heap(void)
{
   D3D12DDI_HDESCRIPTORHEAP list[1];
   D3D12DDI_GPU_DESCRIPTOR_HANDLE cbv_handle;
   const struct d3d12_fake_backend_bind_call *bind;

   prepare();
   use_rs(mix_mem);
   list[0] = heap_handle(samp);
   d3d12_cmd_set_descriptor_heaps(&heaps, &state, 1, list);
   CHECK(heaps.cbv_srv_uav == NULL);
   cbv_handle = gpu_at(cbv_a, 1);
   d3d12_cmd_set_compute_root_descriptor_table(&heaps, &state, 3, cbv_handle);
   d3d12_cmd_set_compute_root_descriptor_table(&heaps, &state, 6, gpu_at(samp, 1));
   d3d12_cmd_set_compute_root_32bit_constant(&heaps, &state, 1, 0x77u, 0);
   bind_mark_now();
   CHECK(apply(apply_cmd()) == S_OK);
   CHECK(bind_count_since("bind:cmd_bind_heap_sets") == 1);
   CHECK(bind_count_since("bind:cmd_push_root") == 1);
   bind = bind_last_since("bind:cmd_bind_heap_sets");
   expect_bound_sets(bind, NULL, samp);
   CHECK(bind != NULL && bind->sets[0] == NULL && bind->sets[2] == NULL);
   CHECK(bind != NULL && bind->sets[1] != NULL);
   CHECK(state.push[11] == 0);
   CHECK(state.push[12] == 1);
   CHECK(state.push[6] == 0x77u);
   CHECK(sink_contains("parameter 3"));
   CHECK(sink_contains("descriptors 0"));
   CHECK(sink_contains("offset written as 0, upload continues"));
   CHECK(state.dirty == 0);
}

/* ---- 直接索引的根签名缺堆 -------------------------------------------------- */

/* 根签名带 CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED（0x400）而 CBV/SRV/UAV 堆没有
 * 设置时，上传写一次原因后继续；设置堆之后不再写。带 SAMPLER_HEAP_DIRECTLY_
 * INDEXED（0x800）而只设置了 CBV/SRV/UAV 堆时写采样器那一行。不带标志、没有
 * 堆时与改动前相同，不写这两行。 */
static void
case_heap_indexing_upload(void)
{
   D3D12DDI_ROOT_SIGNATURE_0100 rs;
   D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100 args;
   D3D12DDI_HDESCRIPTORHEAP list[1];
   unsigned char *views_mem;
   unsigned char *samplers_mem;
   const char *views_line = "has CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED but no "
                            "CBV/SRV/UAV heap is set";
   const char *samplers_line = "has SAMPLER_HEAP_DIRECTLY_INDEXED but no "
                               "sampler heap is set";

   memset(&rs, 0, sizeof(rs));
   rs.Flags = (D3D12DDI_ROOT_SIGNATURE_FLAGS)
      D3D12DDI_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED;
   memset(&args, 0, sizeof(args));
   args.Version = D3D12_RSIG_VERSION_1_2;
   args.pRootSignature_1_2 = &rs;
   args.NodeMask = 1;
   views_mem = create_rs(&args);
   CHECK(views_mem != NULL);
   CHECK(d3d12_root_signature_heap_indexing(rs_of(views_mem)) ==
         D3D12_RSIG_HEAP_INDEXED_VIEWS);

   /* 没有设置两块堆：连续上传两次，只写一行原因，上传仍然成功。 */
   prepare();
   use_rs(views_mem);
   CHECK(apply(apply_cmd()) == S_OK);
   CHECK(apply(apply_cmd()) == S_OK);
   CHECK(sink_count(views_line) == 1);
   CHECK(sink_contains("root upload: root state "));
   CHECK(sink_contains("Flags=0x00000400"));
   CHECK(!sink_contains(samplers_line));

   /* 设置 CBV/SRV/UAV 堆之后不再写。 */
   sink_reset();
   list[0] = heap_handle(cbv_a);
   d3d12_cmd_set_descriptor_heaps(&heaps, &state, 1, list);
   CHECK(apply(apply_cmd()) == S_OK);
   CHECK(!sink_contains(views_line));

   /* 不带标志、没有堆：与改动前相同，不写直接索引的原因行。 */
   prepare();
   use_rs(mix_mem);
   CHECK(apply(apply_cmd()) == S_OK);
   CHECK(!sink_contains("root upload:"));

   /* 0x800 的根签名，只设置了 CBV/SRV/UAV 堆：写采样器那一行。 */
   memset(&rs, 0, sizeof(rs));
   rs.Flags = (D3D12DDI_ROOT_SIGNATURE_FLAGS)
      D3D12DDI_ROOT_SIGNATURE_FLAG_SAMPLER_HEAP_DIRECTLY_INDEXED;
   samplers_mem = create_rs(&args);
   CHECK(samplers_mem != NULL);
   CHECK(d3d12_root_signature_heap_indexing(rs_of(samplers_mem)) ==
         D3D12_RSIG_HEAP_INDEXED_SAMPLERS);
   prepare();
   use_rs(samplers_mem);
   list[0] = heap_handle(cbv_a);
   d3d12_cmd_set_descriptor_heaps(&heaps, &state, 1, list);
   CHECK(heaps.sampler == NULL);
   CHECK(apply(apply_cmd()) == S_OK);
   CHECK(sink_count(samplers_line) == 1);
   CHECK(sink_contains("Flags=0x00000800"));
   CHECK(!sink_contains(views_line));

   d3d12_cmd_root_reset(&heaps, &state);
   destroy_rs(views_mem);
   destroy_rs(samplers_mem);
}

static void
case_apply_null_signature(void)
{
   uint32_t dirty;

   prepare();
   CHECK(apply(apply_cmd()) == E_INVALIDARG);
   CHECK(sink_contains("root signature is NULL"));
   CHECK(state.dirty == 0);

   sink_reset();
   use_rs(mix_mem);
   set_both_heaps(cbv_a);
   use_rs(NULL);
   dirty = state.dirty;
   CHECK(state.signature == NULL);
   CHECK(dirty != 0);
   bind_mark_now();
   CHECK(apply(apply_cmd()) == E_INVALIDARG);
   CHECK(state.signature == NULL);
   CHECK(state.dirty == dirty);
   CHECK(bind_count_since("bind:cmd_bind_heap_sets") == 0);
   CHECK(bind_count_since("bind:cmd_push_root") == 0);
   CHECK(d3d12_root_apply_compute(NULL, &heaps, &state, apply_cmd()) ==
         E_INVALIDARG);
   CHECK(sink_contains("a required pointer is NULL"));
}

/* 开发板实测的空根签名：0 个参数，推常量为 0 个双字。堆代数变化时仍绑定，
 * 不调用推常量。 */
static void
case_apply_zero_dwords(void)
{
   struct d3d12_root_signature_layout layout;

   prepare();
   use_rs(empty_mem);
   d3d12_root_signature_get_layout(rs_of(empty_mem), &layout);
   CHECK(layout.push_constant_dwords == 0);
   CHECK(layout.num_parameters == 0);
   set_both_heaps(cbv_a);
   CHECK(state.dirty != 0);
   bind_mark_now();
   CHECK(apply(apply_cmd()) == S_OK);
   CHECK(bind_count_since("bind:cmd_bind_heap_sets") == 1);
   CHECK(bind_count_since("bind:cmd_push_root") == 0);
   expect_bound_sets(bind_last_since("bind:cmd_bind_heap_sets"), cbv_a, samp);
   CHECK(state.dirty == 0);
   CHECK(state.uploaded_generation == heaps.generation);

   state.dirty = D3D12_ROOT_DIRTY_PUSH;
   bind_mark_now();
   CHECK(apply(apply_cmd()) == S_OK);
   CHECK(bind_count_since("bind:cmd_bind_heap_sets") == 0);
   CHECK(bind_count_since("bind:cmd_push_root") == 0);
   CHECK(state.dirty == 0);
}

/* 后端失败时返回它的 HRESULT。脏标记与已上传的堆代数保留，表偏移不写入。 */
static void
case_apply_backend_fail(void)
{
   uint32_t dirty;
   uint64_t uploaded;
   uint32_t word;

   prepare();
   use_rs(mix_mem);
   set_both_heaps(cbv_a);
   d3d12_cmd_set_compute_root_32bit_constant(&heaps, &state, 1, 0x55u, 0);
   d3d12_cmd_set_compute_root_descriptor_table(&heaps, &state, 3, gpu_at(cbv_a, 1));
   dirty = state.dirty;
   uploaded = state.uploaded_generation;
   CHECK(state.push[11] == 0);
   bind_mark_now();
   CHECK(apply(NULL) == E_FAIL);
   CHECK(state.dirty == dirty);
   CHECK(state.uploaded_generation == uploaded);
   CHECK(state.push[11] == 0);
   CHECK(state.push[6] == 0x55u);
   CHECK(bind_count_since("bind:cmd_bind_heap_sets") == 1);
   CHECK(bind_count_since("bind:cmd_push_root") == 0);

   CHECK(apply(apply_cmd()) == S_OK);
   CHECK(state.push[11] == 1);
   CHECK(state.dirty == 0);
   CHECK(state.uploaded_generation == heaps.generation);

   d3d12_cmd_set_compute_root_32bit_constant(&heaps, &state, 1, 0x66u, 0);
   dirty = state.dirty;
   uploaded = state.uploaded_generation;
   word = state.push[6];
   CHECK(word == 0x66u);
   bind_mark_now();
   CHECK(apply(NULL) == E_FAIL);
   CHECK(state.dirty == dirty);
   CHECK(state.uploaded_generation == uploaded);
   CHECK(state.push[6] == word);
   CHECK(state.push[11] == 1);
   CHECK(bind_count_since("bind:cmd_bind_heap_sets") == 0);
   CHECK(bind_count_since("bind:cmd_push_root") == 1);

   CHECK(apply(apply_cmd()) == S_OK);
   CHECK(state.dirty == 0);
   CHECK(state.push[6] == 0x66u);
   CHECK(state.uploaded_generation == heaps.generation);
}

/* 图形入口（带入口名的通用版）写图形绑定点的状态：入口名进日志行首，两个
 * 绑定点的状态互不相干，同一原因在两个入口各写第一次。 */
static void
case_graphics_entries(void)
{
   const uint32_t many[3] = {0x21u, 0x22u, 0x23u};
   D3D12DDI_GPU_DESCRIPTOR_HANDLE gpu;
   D3D12DDI_HROOTSIGNATURE h;

   prepare();
   memset(&gfx_state, 0, sizeof(gfx_state));

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = mix_mem;
   d3d12_cmd_set_root_signature(&heaps, &gfx_state,
                                "pfnSetGraphicsRootSignature", h);
   CHECK(gfx_state.signature == rs_of(mix_mem));
   CHECK(gfx_state.dirty == (D3D12_ROOT_DIRTY_PUSH | D3D12_ROOT_DIRTY_TABLES));
   /* 同一根签名再设：字与脏标记保持原样（与计算入口同一规则）。 */
   gfx_state.dirty = 0;
   d3d12_cmd_set_root_signature(&heaps, &gfx_state,
                                "pfnSetGraphicsRootSignature", h);
   CHECK(gfx_state.dirty == 0);

   d3d12_cmd_set_root_32bit_constants(&heaps, &gfx_state,
                                      "pfnSetGraphicsRoot32BitConstants", 1,
                                      3, many, 0);
   d3d12_cmd_set_root_32bit_constant(&heaps, &gfx_state,
                                     "pfnSetGraphicsRoot32BitConstant", 5,
                                     0x24u, 0);
   d3d12_cmd_set_root_constant_buffer_view(
      &heaps, &gfx_state, "pfnSetGraphicsRootConstantBufferView", 0,
      0x33445566778899a0ull);
   d3d12_cmd_set_root_shader_resource_view(
      &heaps, &gfx_state, "pfnSetGraphicsRootShaderResourceView", 2, 0x300ull);
   d3d12_cmd_set_root_unordered_access_view(
      &heaps, &gfx_state, "pfnSetGraphicsRootUnorderedAccessView", 4,
      0x400000004ull);
   gpu = d3d12_descriptor_heap_gpu_start(make_device(), heap_handle(cbv_a));
   CHECK(gpu.ptr != 0);
   d3d12_cmd_set_root_descriptor_table(&heaps, &gfx_state,
                                       "pfnSetGraphicsRootDescriptorTable", 3,
                                       gpu);

   CHECK(gfx_state.push[0] == 0x778899a0u);
   CHECK(gfx_state.push[1] == 0x33445566u);
   CHECK(gfx_state.push[6] == 0x21u);
   CHECK(gfx_state.push[7] == 0x22u);
   CHECK(gfx_state.push[8] == 0x23u);
   CHECK(gfx_state.push[10] == 0x24u);
   CHECK(gfx_state.push[2] == 0x300u);
   CHECK(gfx_state.push[4] == 0x00000004u);
   CHECK(gfx_state.push[5] == 0x4u);
   CHECK(gfx_state.table_handle[3] == gpu.ptr);
   CHECK(gfx_state.dirty == (D3D12_ROOT_DIRTY_PUSH | D3D12_ROOT_DIRTY_TABLES));
   /* 计算绑定点的状态不受图形入口影响。 */
   CHECK(state.signature == NULL);
   CHECK(state.dirty == 0);

   /* 类型不符的拒绝：入口名在行首。 */
   sink_reset();
   d3d12_cmd_set_root_32bit_constant(&heaps, &gfx_state,
                                     "pfnSetGraphicsRoot32BitConstant", 0,
                                     1u, 0);
   CHECK(sink_contains("pfnSetGraphicsRoot32BitConstant: root state"));
   CHECK(sink_contains("type CBV (2), this entry requires 32BIT_CONSTANTS"));

   /* 计算入口同一原因另写第一次：计数按入口各记。 */
   sink_reset();
   use_rs(mix_mem);
   d3d12_cmd_set_compute_root_32bit_constant(&heaps, &state, 0, 1u, 0);
   CHECK(sink_contains("pfnSetComputeRoot32BitConstant: root state"));
   CHECK(sink_contains("type CBV (2), this entry requires 32BIT_CONSTANTS"));
}

/* 推常量归属：计算推送后图形上传按有脏处理再推一次，推回计算同样再推；作废
 * 把归属写成 NONE，两个绑定点的下一次上传都重新推送。图形上传交全部图形阶
 * 段与四套集合；根签名没有静态采样器，第 3 套为空。 */
static void
case_graphics_push_owner(void)
{
   D3D12DDI_GPU_DESCRIPTOR_HANDLE bad;
   const struct d3d12_fake_backend_bind_call *bind;
   const struct d3d12_fake_backend_bind_call *push;

   prepare();
   memset(&gfx_state, 0, sizeof(gfx_state));
   use_rs(mix_mem);
   set_both_heaps(cbv_a);
   d3d12_cmd_set_compute_root_32bit_constant(&heaps, &state, 1, 0x11111111u,
                                             0);
   d3d12_cmd_set_compute_root_descriptor_table(&heaps, &state, 3,
                                               gpu_at(cbv_a, 1));
   d3d12_cmd_set_compute_root_descriptor_table(&heaps, &state, 6,
                                               gpu_at(samp, 1));
   CHECK(heaps.push_owner == D3D12_ROOT_PUSH_OWNER_NONE);

   /* 计算第一次：绑定与推送，归属写成计算。 */
   bind_mark_now();
   CHECK(apply(apply_cmd()) == S_OK);
   CHECK(bind_count_since("bind:cmd_bind_heap_sets") == 1);
   CHECK(bind_count_since("bind:cmd_push_root") == 1);
   push = bind_last_since("bind:cmd_push_root");
   CHECK(push != NULL && push->stages == APPLY_STAGE_COMPUTE);
   CHECK(heaps.push_owner == D3D12_ROOT_PUSH_OWNER_COMPUTE);

   /* 计算再传一次：归属是自己，不推送。 */
   bind_mark_now();
   CHECK(apply(apply_cmd()) == S_OK);
   CHECK(bind_count_since("bind:cmd_bind_heap_sets") == 0);
   CHECK(bind_count_since("bind:cmd_push_root") == 0);

   /* 图形第一次：归属不是自己，推常量照推；绑定按图形自己的已上传代数进行。
    * 阶段是全部图形阶段，四套集合的交法与计算相同，第 3 套为空。 */
   use_gfx_rs();
   d3d12_cmd_set_root_32bit_constant(&heaps, &gfx_state,
                                     "pfnSetGraphicsRoot32BitConstant", 1,
                                     0x22222222u, 0);
   d3d12_cmd_set_root_descriptor_table(&heaps, &gfx_state,
                                       "pfnSetGraphicsRootDescriptorTable", 3,
                                       gpu_at(cbv_a, 1));
   d3d12_cmd_set_root_descriptor_table(&heaps, &gfx_state,
                                       "pfnSetGraphicsRootDescriptorTable", 6,
                                       gpu_at(samp, 1));
   bind_mark_now();
   CHECK(apply_graphics(apply_cmd()) == S_OK);
   CHECK(bind_count_since("bind:cmd_bind_heap_sets") == 1);
   CHECK(bind_count_since("bind:cmd_push_root") == 1);
   bind = bind_last_since("bind:cmd_bind_heap_sets");
   CHECK(bind != NULL && bind->stages == APPLY_STAGE_ALL_GRAPHICS);
   CHECK(bind != NULL && bind->sets[3] == NULL);
   expect_bound_sets_stages(bind, APPLY_STAGE_ALL_GRAPHICS, cbv_a, samp);
   push = bind_last_since("bind:cmd_push_root");
   CHECK(push != NULL && push->stages == APPLY_STAGE_ALL_GRAPHICS);
   CHECK(push != NULL && push->dwords == 13);
   CHECK(gfx_state.push[6] == 0x22222222u);
   CHECK(heaps.push_owner == D3D12_ROOT_PUSH_OWNER_GRAPHICS);

   /* 图形再传一次：不绑定也不推送。 */
   bind_mark_now();
   CHECK(apply_graphics(apply_cmd()) == S_OK);
   CHECK(bind_count_since("bind:cmd_bind_heap_sets") == 0);
   CHECK(bind_count_since("bind:cmd_push_root") == 0);

   /* 计算第三次：归属已是图形，推常量再推一次（三次推送的前两次见上）。
    * 绑定不重复：计算的已上传代数与堆代数相同。 */
   bind_mark_now();
   CHECK(apply(apply_cmd()) == S_OK);
   CHECK(bind_count_since("bind:cmd_bind_heap_sets") == 0);
   CHECK(bind_count_since("bind:cmd_push_root") == 1);
   push = bind_last_since("bind:cmd_push_root");
   CHECK(push != NULL && push->stages == APPLY_STAGE_COMPUTE);
   CHECK(heaps.push_owner == D3D12_ROOT_PUSH_OWNER_COMPUTE);

   /* 作废（内部计算着色器派发后的同一入口）：归属写成 NONE，两个绑定点的
    * 下一次上传都重新推送。图形一侧不重新绑定：内部着色器不改图形的描述符
    * 状态，图形的已上传代数仍与堆代数相同。 */
   d3d12_cmd_root_invalidate(&heaps, &state);
   CHECK(heaps.push_owner == D3D12_ROOT_PUSH_OWNER_NONE);
   bind_mark_now();
   CHECK(apply_graphics(apply_cmd()) == S_OK);
   CHECK(bind_count_since("bind:cmd_bind_heap_sets") == 0);
   CHECK(bind_count_since("bind:cmd_push_root") == 1);
   bind_mark_now();
   CHECK(apply(apply_cmd()) == S_OK);
   CHECK(bind_count_since("bind:cmd_bind_heap_sets") == 1);
   CHECK(bind_count_since("bind:cmd_push_root") == 1);
   CHECK(heaps.push_owner == D3D12_ROOT_PUSH_OWNER_COMPUTE);

   /* 图形上传的日志行首是 d3d12_root_apply_graphics：坏句柄的偏移行写它的
    * 名字，计数键也是它。 */
   sink_reset();
   bad = gpu_at(cbv_a, 0);
   bad.ptr += 32ull;
   d3d12_cmd_set_root_descriptor_table(&heaps, &gfx_state,
                                       "pfnSetGraphicsRootDescriptorTable", 3,
                                       bad);
   bind_mark_now();
   CHECK(apply_graphics(apply_cmd()) == S_OK);
   CHECK(bind_count_since("bind:cmd_push_root") == 1);
   CHECK(sink_contains("d3d12_root_apply_graphics: root state"));
   CHECK(sink_contains("offset written as 0, upload continues"));
   CHECK(gfx_state.push[11] == 0);

   /* 没有根签名的图形上传：返回 E_INVALIDARG，行首同样是它的名字。 */
   sink_reset();
   d3d12_cmd_set_root_signature(&heaps, &gfx_state,
                                "pfnSetGraphicsRootSignature", make_null_rs());
   CHECK(gfx_state.signature == NULL);
   bind_mark_now();
   CHECK(apply_graphics(apply_cmd()) == E_INVALIDARG);
   CHECK(bind_count_since("bind:cmd_bind_heap_sets") == 0);
   CHECK(bind_count_since("bind:cmd_push_root") == 0);
   CHECK(sink_contains("d3d12_root_apply_graphics: root state"));
   CHECK(sink_contains("root signature is NULL"));
}

/* 第 3 套（静态采样器集合）随根签名变化。两个根签名各带一个静态采样器，取值
 * 是开发板实测的两种输入：gsh_res 的点过滤、MaxAnisotropy=0；-tex 采样器子测
 * 试的各向异性过滤、三种寻址重复、MaxAnisotropy=16、ComparisonFunc=0。
 * - 第一次上传绑定四套，第 3 套是第一个根签名的集合；再传一次不重绑；
 * - 堆不变、换成第二个根签名：重绑，第 3 套换成第二个集合；
 * - 换成没有静态采样器的根签名：重绑，第 3 套为空；
 * - 后端失败时最近一次绑定的第 3 套保留，下一次成功上传再绑。
 * 上传只比较集合指针，不读集合的内容。 */
static void
case_static_sampler_set(void)
{
   D3D12DDI_STATIC_SAMPLER_0100 samplers[2];
   D3D12DDI_ROOT_SIGNATURE_0100 rs_desc[2];
   D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100 args[2];
   unsigned char *mem[2];
   void *set[2];
   const struct d3d12_fake_backend_bind_call *bind;
   unsigned i;

   prepare();
   memset(samplers, 0, sizeof(samplers));
   samplers[0].Filter = D3D12DDI_FILTER_MIN_MAG_MIP_POINT;
   samplers[0].AddressU = D3D12DDI_TEXTURE_ADDRESS_MODE_CLAMP;
   samplers[0].AddressV = D3D12DDI_TEXTURE_ADDRESS_MODE_CLAMP;
   samplers[0].AddressW = D3D12DDI_TEXTURE_ADDRESS_MODE_CLAMP;
   samplers[0].MaxAnisotropy = 0;
   samplers[0].ComparisonFunc = D3D12DDI_COMPARISON_FUNC_NEVER;
   samplers[0].MaxLOD = 3.402823466e+38f;
   samplers[0].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   samplers[1].Filter = D3D12DDI_FILTER_ANISOTROPIC;
   samplers[1].AddressU = D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP;
   samplers[1].AddressV = D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP;
   samplers[1].AddressW = D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP;
   samplers[1].MaxAnisotropy = 16;
   samplers[1].ComparisonFunc = (D3D12DDI_COMPARISON_FUNC)0;
   samplers[1].MaxLOD = 3.402823466e+38f;
   samplers[1].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_PIXEL;

   /* 集合内存要可写映射：根签名把编码写进去。 */
   d3d12_fake_backend_set_writable_mapping(1);
   for (i = 0; i < 2; i++) {
      memset(&rs_desc[i], 0, sizeof(rs_desc[i]));
      rs_desc[i].NumStaticSamplers = 1;
      rs_desc[i].pStaticSamplers = &samplers[i];
      memset(&args[i], 0, sizeof(args[i]));
      args[i].Version = D3D12_RSIG_VERSION_1_2;
      args[i].pRootSignature_1_2 = &rs_desc[i];
      args[i].NodeMask = 1;
      mem[i] = create_rs(&args[i]);
      set[i] = d3d12_root_signature_static_sampler_set(rs_of(mem[i]));
      CHECK(set[i] != NULL);
   }
   CHECK(set[0] != set[1]);

   use_rs(mem[0]);
   set_both_heaps(cbv_a);
   bind_mark_now();
   CHECK(apply(apply_cmd()) == S_OK);
   CHECK(bind_count_since("bind:cmd_bind_heap_sets") == 1);
   bind = bind_last_since("bind:cmd_bind_heap_sets");
   CHECK(bind != NULL && bind->sets[3] == set[0]);
   CHECK(bind != NULL && bind->sets[1] != NULL);
   CHECK(state.bound_static_set == set[0]);

   bind_mark_now();
   CHECK(apply(apply_cmd()) == S_OK);
   CHECK(bind_count_since("bind:cmd_bind_heap_sets") == 0);

   /* 堆代数不变，只换根签名。 */
   use_rs(mem[1]);
   CHECK(state.uploaded_generation == heaps.generation);
   bind_mark_now();
   CHECK(apply(apply_cmd()) == S_OK);
   CHECK(bind_count_since("bind:cmd_bind_heap_sets") == 1);
   bind = bind_last_since("bind:cmd_bind_heap_sets");
   CHECK(bind != NULL && bind->sets[3] == set[1]);
   CHECK(state.bound_static_set == set[1]);

   /* 后端失败：最近一次绑定的第 3 套不变，下一次成功上传再绑第一个集合。 */
   use_rs(mem[0]);
   bind_mark_now();
   CHECK(apply(NULL) == E_FAIL);
   CHECK(state.bound_static_set == set[1]);
   CHECK(apply(apply_cmd()) == S_OK);
   bind = bind_last_since("bind:cmd_bind_heap_sets");
   CHECK(bind != NULL && bind->sets[3] == set[0]);
   CHECK(state.bound_static_set == set[0]);

   /* 换成没有静态采样器的根签名：第 3 套为空，同样重绑。 */
   use_rs(cbv_mem);
   bind_mark_now();
   CHECK(apply(apply_cmd()) == S_OK);
   CHECK(bind_count_since("bind:cmd_bind_heap_sets") == 1);
   bind = bind_last_since("bind:cmd_bind_heap_sets");
   CHECK(bind != NULL && bind->sets[3] == NULL);
   CHECK(state.bound_static_set == NULL);

   /* 图形绑定点各记各的：图形第一次上传同样交第一个集合。 */
   memset(&gfx_state, 0, sizeof(gfx_state));
   {
      D3D12DDI_HROOTSIGNATURE h;

      memset(&h, 0, sizeof(h));
      h.pDrvPrivate = mem[0];
      d3d12_cmd_set_root_signature(&heaps, &gfx_state,
                                   "pfnSetGraphicsRootSignature", h);
   }
   bind_mark_now();
   CHECK(apply_graphics(apply_cmd()) == S_OK);
   bind = bind_last_since("bind:cmd_bind_heap_sets");
   CHECK(bind != NULL && bind->stages == APPLY_STAGE_ALL_GRAPHICS);
   CHECK(bind != NULL && bind->sets[3] == set[0]);
   CHECK(state.bound_static_set == NULL);

   /* 复位清掉最近一次绑定的第 3 套。 */
   d3d12_cmd_root_reset(&heaps, &state);
   CHECK(state.bound_static_set == NULL);
   memset(&gfx_state, 0, sizeof(gfx_state));

   destroy_rs(mem[0]);
   destroy_rs(mem[1]);
}

/* 光追与计算共用同一份计算根参数状态（list->root_state），但落在 PanVK 的两个
 * 独立描述符状态（state.rt 与 state.compute）：先光追派发、再切计算派发（同一
 * 命令列表与同一堆，对应 vkd3d-proton test_raytracing Plain）时，计算一侧必须
 * 重新绑一次描述符集，反之亦然；作废同时作废两侧；光追侧合并的静态采样器集合不
 * 扰动计算侧的记账。 */
static void
case_raytracing_compute_bind(void)
{
   void *rt_static_a = (void *)(uintptr_t)0xAA01u;
   void *rt_static_b = (void *)(uintptr_t)0xBB02u;
   const struct d3d12_fake_backend_bind_call *bind;
   const struct d3d12_fake_backend_bind_call *push;

   prepare();
   d3d12_fake_backend_reset();
   use_rs(mix_mem);
   set_both_heaps(cbv_a);
   d3d12_cmd_set_compute_root_32bit_constant(&heaps, &state, 1, 0x12345678u, 0);
   d3d12_cmd_set_compute_root_descriptor_table(&heaps, &state, 3,
                                               gpu_at(cbv_a, 0));

   /* 1. 先光追：按光追阶段绑四套并推常量。 */
   bind_mark_now();
   CHECK(apply_raytracing(NULL, apply_cmd()) == S_OK);
   CHECK(bind_count_since("bind:cmd_bind_heap_sets") == 1);
   CHECK(bind_count_since("bind:cmd_push_root") == 1);
   bind = bind_last_since("bind:cmd_bind_heap_sets");
   CHECK(bind != NULL && bind->stages == APPLY_STAGE_RAYTRACING);
   expect_bound_sets_stages(bind, APPLY_STAGE_RAYTRACING, cbv_a, samp);
   push = bind_last_since("bind:cmd_push_root");
   CHECK(push != NULL && push->stages == APPLY_STAGE_RAYTRACING);
   CHECK(heaps.push_owner == D3D12_ROOT_PUSH_OWNER_RAYTRACING);

   /* 2. 堆不变、紧接切到计算派发：计算绑定点尚未绑过，必须按计算阶段绑一次
    * 并重推常量。 */
   bind_mark_now();
   CHECK(apply(apply_cmd()) == S_OK);
   CHECK(bind_count_since("bind:cmd_bind_heap_sets") == 1);
   CHECK(bind_count_since("bind:cmd_push_root") == 1);
   bind = bind_last_since("bind:cmd_bind_heap_sets");
   CHECK(bind != NULL && bind->stages == APPLY_STAGE_COMPUTE);
   expect_bound_sets_stages(bind, APPLY_STAGE_COMPUTE, cbv_a, samp);
   push = bind_last_since("bind:cmd_push_root");
   CHECK(push != NULL && push->stages == APPLY_STAGE_COMPUTE);
   CHECK(heaps.push_owner == D3D12_ROOT_PUSH_OWNER_COMPUTE);

   /* 3. 连续第二次计算派发：不再重绑也不再重推。 */
   bind_mark_now();
   CHECK(apply(apply_cmd()) == S_OK);
   CHECK(bind_count_since("bind:cmd_bind_heap_sets") == 0);
   CHECK(bind_count_since("bind:cmd_push_root") == 0);

   /* 4. 堆与第 3 套不变，切回光追：光追绑定点已有同一代集合，不重绑，只按光追
    * 阶段重推常量。 */
   bind_mark_now();
   CHECK(apply_raytracing(NULL, apply_cmd()) == S_OK);
   CHECK(bind_count_since("bind:cmd_bind_heap_sets") == 0);
   CHECK(bind_count_since("bind:cmd_push_root") == 1);
   push = bind_last_since("bind:cmd_push_root");
   CHECK(push != NULL && push->stages == APPLY_STAGE_RAYTRACING);

   /* 5. 光追带合并静态采样器集合：只重绑光追一侧；切回计算时计算侧第 3 套仍为
    * NULL，不重绑；光追再换另一份合并集合时重绑光追一侧。 */
   bind_mark_now();
   CHECK(apply_raytracing(rt_static_a, apply_cmd()) == S_OK);
   CHECK(bind_count_since("bind:cmd_bind_heap_sets") == 1);
   bind = bind_last_since("bind:cmd_bind_heap_sets");
   CHECK(bind != NULL && bind->stages == APPLY_STAGE_RAYTRACING);
   CHECK(bind != NULL && bind->sets[3] == rt_static_a);

   bind_mark_now();
   CHECK(apply(apply_cmd()) == S_OK);
   CHECK(bind_count_since("bind:cmd_bind_heap_sets") == 0);
   CHECK(bind_count_since("bind:cmd_push_root") == 1);

   bind_mark_now();
   CHECK(apply_raytracing(rt_static_b, apply_cmd()) == S_OK);
   CHECK(bind_count_since("bind:cmd_bind_heap_sets") == 1);
   bind = bind_last_since("bind:cmd_bind_heap_sets");
   CHECK(bind != NULL && bind->stages == APPLY_STAGE_RAYTRACING);
   CHECK(bind != NULL && bind->sets[3] == rt_static_b);

   /* 6. 反向（新命令缓冲先计算再光追，两者第 3 套同为 NULL）：作废后先计算、
    * 再光追，两侧各绑一次。 */
   d3d12_cmd_root_invalidate(&heaps, &state);
   bind_mark_now();
   CHECK(apply(apply_cmd()) == S_OK);
   CHECK(bind_count_since("bind:cmd_bind_heap_sets") == 1);
   bind = bind_last_since("bind:cmd_bind_heap_sets");
   CHECK(bind != NULL && bind->stages == APPLY_STAGE_COMPUTE);

   bind_mark_now();
   CHECK(apply_raytracing(NULL, apply_cmd()) == S_OK);
   CHECK(bind_count_since("bind:cmd_bind_heap_sets") == 1);
   bind = bind_last_since("bind:cmd_bind_heap_sets");
   CHECK(bind != NULL && bind->stages == APPLY_STAGE_RAYTRACING);
   CHECK(bind != NULL && bind->sets[3] == NULL);
}

int
main(void)
{
   struct d3d12_device_live_counts live;
   DWORD n;

   n = GetEnvironmentVariableA("RK_D3D12_VERBOSE", saved_verbose,
                               sizeof(saved_verbose));
   saved_verbose_present = (n > 0 && n < sizeof(saved_verbose));

   d3d12_log_set_sink(sink_collect, NULL);
   create_device();
   d3d12_device_live_objects(&dev_mem, &live);
   baseline_allocations = live.allocations;
   memset(&heaps, 0, sizeof(heaps));
   memset(&state, 0, sizeof(state));
   memset(&gfx_state, 0, sizeof(gfx_state));

   cbv_a = create_one(D3D12DDI_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 4,
                      D3D12DDI_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE);
   cbv_b = create_one(D3D12DDI_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 4,
                      D3D12DDI_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE);
   samp = create_one(D3D12DDI_DESCRIPTOR_HEAP_TYPE_SAMPLER, 2,
                     D3D12DDI_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE);
   cpu_cbv = create_one(D3D12DDI_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 1,
                        D3D12DDI_DESCRIPTOR_HEAP_FLAG_CPU_VISIBLE);
   cpu_rtv = create_one(D3D12DDI_DESCRIPTOR_HEAP_TYPE_RTV, 1,
                        D3D12DDI_DESCRIPTOR_HEAP_FLAG_CPU_VISIBLE);
   cpu_dsv = create_one(D3D12DDI_DESCRIPTOR_HEAP_TYPE_DSV, 1,
                        D3D12DDI_DESCRIPTOR_HEAP_FLAG_CPU_VISIBLE);
   build_signatures();
   CHECK(d3d12_root_signature_live_count() == 3);

   case_interleaved();
   case_same_and_switch();
   case_empty_signature();
   case_reject_parameter();
   case_table_and_heaps();
   case_duplicate_and_zero();
   case_reject_heaps();
   case_clear_reset_invalidate();
   case_apply_sequence();
   case_apply_bad_handle();
   case_apply_board_minlod();
   case_apply_no_heap();
   case_heap_indexing_upload();
   case_apply_null_signature();
   case_apply_zero_dwords();
   case_apply_backend_fail();
   case_graphics_entries();
   case_graphics_push_owner();
   case_static_sampler_set();
   case_raytracing_compute_bind();

   destroy_rs(mix_mem);
   destroy_rs(cbv_mem);
   destroy_rs(empty_mem);
   CHECK(d3d12_root_signature_live_count() == 0);
   destroy_heap(cbv_a);
   destroy_heap(cbv_b);
   destroy_heap(samp);
   destroy_heap(cpu_cbv);
   destroy_heap(cpu_rtv);
   destroy_heap(cpu_dsv);
   CHECK(live_allocations() == baseline_allocations);

   destroy_device();
   CHECK(sink_contains("unreleased after teardown: allocations=0, contexts=0, "
                       "sync objects=0"));
   CHECK(d3d12_device_live_count() == 0);
   d3d12_log_set_sink(NULL, NULL);
   if (saved_verbose_present)
      SetEnvironmentVariableA("RK_D3D12_VERBOSE", saved_verbose);
   else
      SetEnvironmentVariableA("RK_D3D12_VERBOSE", NULL);

   printf("d3d12_cmd_root_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
