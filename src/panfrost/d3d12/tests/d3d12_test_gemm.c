/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 单测用的 SM 5 GEMM 计算着色器：fxc 现编、dxilconv 现转（说明见
 * d3d12_test_gemm.h）。两个 DLL 按名字从系统目录装入，不链接导入库；本机没有时
 * 返回原因，由调用方记为跳过。
 */

#include "d3d12_test_gemm.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* 自写的分块矩阵乘：C = alpha × A × B + beta × C（行主序 fp32）。一个组算 C 的
 * 16×16 块，每个调用算同一列上相隔 8 行的两个元素；A、B 按 32 宽的 K 块经组共享
 * 内存分块读入（各 512 个 float，即 2048 字节）。组号除以每行的块数得块的行、
 * 余数得块的列（g_dims.w 来自常量，fxc 编成一条 udiv）。第一个调用给 u3 的计数
 * 加 1。常量缓冲 15 个 uint4，即 60 个双字。 */
static const char gemm_hlsl[] =
   "cbuffer Gemm : register(b0)\n"
   "{\n"
   "   uint4 g_dims;\n"     /* x = M、y = N、z = K、w = 每行的块数 */
   "   uint4 g_strides;\n"  /* x、y、z = A、B、C 的行宽，w = K 块数 */
   "   float4 g_scale;\n"   /* x = alpha、y = beta */
   "   uint4 g_pad[12];\n"
   "};\n"
   "RWByteAddressBuffer A : register(u0);\n"
   "RWByteAddressBuffer B : register(u1);\n"
   "RWByteAddressBuffer C : register(u2);\n"
   "RWByteAddressBuffer Stats : register(u3);\n"
   "groupshared float s_a[512];\n"
   "groupshared float s_b[512];\n"
   "[numthreads(16, 8, 1)]\n"
   "void main(uint3 gid : SV_GroupID, uint3 tid : SV_GroupThreadID,\n"
   "          uint gi : SV_GroupIndex)\n"
   "{\n"
   "   uint tile_row = gid.x / g_dims.w;\n"
   "   uint tile_col = gid.x % g_dims.w;\n"
   "   uint row0 = tile_row * 16;\n"
   "   uint col0 = tile_col * 16;\n"
   "   float acc0 = 0.0;\n"
   "   float acc1 = 0.0;\n"
   "   for (uint kb = 0; kb < g_strides.w; kb++) {\n"
   "      uint k0 = kb * 32;\n"
   "      [unroll] for (uint j = 0; j < 4; j++) {\n"
   "         uint idx = gi + j * 128;\n"
   "         uint ar = idx / 32;\n"
   "         uint ac = idx % 32;\n"
   "         uint br = idx / 16;\n"
   "         uint bc = idx % 16;\n"
   "         s_a[idx] = asfloat(A.Load(((row0 + ar) * g_strides.x + k0 + ac) * 4));\n"
   "         s_b[idx] = asfloat(B.Load(((k0 + br) * g_strides.y + col0 + bc) * 4));\n"
   "      }\n"
   "      GroupMemoryBarrierWithGroupSync();\n"
   "      [unroll] for (uint k = 0; k < 32; k++) {\n"
   "         float b = s_b[k * 16 + tid.x];\n"
   "         acc0 = mad(s_a[tid.y * 32 + k], b, acc0);\n"
   "         acc1 = mad(s_a[(tid.y + 8) * 32 + k], b, acc1);\n"
   "      }\n"
   "      GroupMemoryBarrierWithGroupSync();\n"
   "   }\n"
   "   uint c0 = ((row0 + tid.y) * g_strides.z + col0 + tid.x) * 4;\n"
   "   uint c1 = ((row0 + tid.y + 8) * g_strides.z + col0 + tid.x) * 4;\n"
   "   C.Store(c0, asuint(g_scale.x * acc0 + g_scale.y * asfloat(C.Load(c0))));\n"
   "   C.Store(c1, asuint(g_scale.x * acc1 + g_scale.y * asfloat(C.Load(c1))));\n"
   "   if (gi == 0)\n"
   "      Stats.InterlockedAdd(0, 1);\n"
   "}\n";

/* ID3DBlob（ID3D10Blob）的前五项虚表，按 d3dcommon.h 的次序。 */
struct gemm_blob;
struct gemm_blob_vtbl {
   HRESULT(STDMETHODCALLTYPE *QueryInterface)(struct gemm_blob *, REFIID,
                                               void **);
   ULONG(STDMETHODCALLTYPE *AddRef)(struct gemm_blob *);
   ULONG(STDMETHODCALLTYPE *Release)(struct gemm_blob *);
   void *(STDMETHODCALLTYPE *GetBufferPointer)(struct gemm_blob *);
   SIZE_T(STDMETHODCALLTYPE *GetBufferSize)(struct gemm_blob *);
};
struct gemm_blob {
   const struct gemm_blob_vtbl *lpVtbl;
};

/* d3dcompiler.h 的 D3DCompile；宏与包含处理接口不用，按指针传 NULL。 */
typedef HRESULT(WINAPI *gemm_d3d_compile)(const void *src, SIZE_T src_size,
                                          const char *source_name,
                                          const void *defines, void *include,
                                          const char *entry,
                                          const char *target, UINT flags1,
                                          UINT flags2, struct gemm_blob **code,
                                          struct gemm_blob **errors);

/* dxilconv.dll 的 IDxbcConverter：IUnknown 三项之后是 Convert（输出缓冲与诊断
 * 文本由转换器用 CoTaskMemAlloc 分配，调用方以 CoTaskMemFree 释放）。接口号与
 * 类号是 DirectX Shader Compiler 公开的标识。 */
struct gemm_converter;
struct gemm_converter_vtbl {
   HRESULT(STDMETHODCALLTYPE *QueryInterface)(struct gemm_converter *, REFIID,
                                               void **);
   ULONG(STDMETHODCALLTYPE *AddRef)(struct gemm_converter *);
   ULONG(STDMETHODCALLTYPE *Release)(struct gemm_converter *);
   HRESULT(STDMETHODCALLTYPE *Convert)(struct gemm_converter *,
                                       const void *dxbc, UINT32 dxbc_size,
                                       const WCHAR *extra_options,
                                       void **dxil, UINT32 *dxil_size,
                                       WCHAR **diag);
};
struct gemm_converter {
   const struct gemm_converter_vtbl *lpVtbl;
};

typedef HRESULT(WINAPI *gemm_dxc_create_instance)(REFCLSID, REFIID, void **);
typedef void(WINAPI *gemm_co_task_mem_free)(void *);

static const GUID gemm_clsid_dxbc_converter = {
   0x4900391e, 0xb752, 0x4edd, { 0xa8, 0x85, 0x6f, 0xb7, 0x6e, 0x25, 0xad, 0xdb }
};
static const GUID gemm_iid_dxbc_converter = {
   0x5f956ed5, 0x78d1, 0x4b15, { 0x82, 0x47, 0xf7, 0x18, 0x76, 0x14, 0xa0, 0x41 }
};

static void
gemm_why(char *why, size_t why_size, const char *fmt, ...)
{
   va_list ap;

   if (why == NULL || why_size == 0)
      return;
   va_start(ap, fmt);
   vsnprintf(why, why_size, fmt, ap);
   va_end(ap);
}

/* 只从系统目录装入，不从当前目录或可执行文件旁边找同名 DLL。 */
static HMODULE
gemm_load_system(const char *name)
{
   return LoadLibraryExA(name, NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
}

int
d3d12_test_dxbc_find_part(const unsigned char *container, size_t size,
                          const char fourcc[4], const unsigned char **data,
                          unsigned *part_size)
{
   uint32_t count;
   uint32_t i;

   if (container == NULL || size < 32 || memcmp(container, "DXBC", 4) != 0)
      return 0;
   memcpy(&count, container + 28, 4);
   for (i = 0; i < count && 32 + 4 * ((size_t)i + 1) <= size; i++) {
      uint32_t off;
      uint32_t len;

      memcpy(&off, container + 32 + 4 * i, 4);
      if (off > size - 8)
         return 0;
      memcpy(&len, container + off + 4, 4);
      if (memcmp(container + off, fourcc, 4) == 0 && len <= size - off - 8) {
         *data = container + off + 8;
         *part_size = len;
         return 1;
      }
   }
   return 0;
}

/* fxc 编 cs_5_0。成功时 *dxbc 指向 malloc 的副本。 */
static int
gemm_compile_dxbc(unsigned char **dxbc, size_t *dxbc_size, char *why,
                  size_t why_size)
{
   HMODULE lib = gemm_load_system("d3dcompiler_47.dll");
   gemm_d3d_compile compile;
   struct gemm_blob *code = NULL;
   struct gemm_blob *errors = NULL;
   HRESULT hr;
   int ok = 0;

   if (lib == NULL) {
      gemm_why(why, why_size, "d3dcompiler_47.dll not found (error %lu)",
               (unsigned long)GetLastError());
      return 0;
   }
   compile = (gemm_d3d_compile)(void (*)(void))GetProcAddress(lib, "D3DCompile");
   if (compile == NULL) {
      gemm_why(why, why_size, "d3dcompiler_47.dll has no D3DCompile");
      FreeLibrary(lib);
      return 0;
   }
   hr = compile(gemm_hlsl, sizeof(gemm_hlsl) - 1, "d3d12_test_gemm.hlsl", NULL,
                NULL, "main", "cs_5_0", 0, 0, &code, &errors);
   if (FAILED(hr) || code == NULL) {
      const char *text = "";

      if (errors != NULL)
         text = (const char *)errors->lpVtbl->GetBufferPointer(errors);
      gemm_why(why, why_size, "D3DCompile cs_5_0 failed: hr=0x%08lx %.160s",
               (unsigned long)hr, text);
   } else {
      SIZE_T n = code->lpVtbl->GetBufferSize(code);

      *dxbc = malloc(n);
      if (*dxbc == NULL) {
         gemm_why(why, why_size, "out of memory for %u DXBC bytes",
                  (unsigned)n);
      } else {
         memcpy(*dxbc, code->lpVtbl->GetBufferPointer(code), n);
         *dxbc_size = n;
         ok = 1;
      }
   }
   if (errors != NULL)
      errors->lpVtbl->Release(errors);
   if (code != NULL)
      code->lpVtbl->Release(code);
   FreeLibrary(lib);
   return ok;
}

/* dxilconv 把 DXBC 容器转成 DXIL 容器，取 DXIL 部件的数据（从程序头开始）。 */
static int
gemm_convert_dxil(const unsigned char *dxbc, size_t dxbc_size,
                  unsigned char **dxil, size_t *dxil_size, char *why,
                  size_t why_size)
{
   HMODULE lib = gemm_load_system("dxilconv.dll");
   HMODULE ole = gemm_load_system("ole32.dll");
   gemm_dxc_create_instance create;
   gemm_co_task_mem_free mem_free = NULL;
   struct gemm_converter *conv = NULL;
   void *out = NULL;
   UINT32 out_size = 0;
   WCHAR *diag = NULL;
   const unsigned char *part = NULL;
   unsigned part_size = 0;
   HRESULT hr;
   int ok = 0;

   if (lib == NULL) {
      gemm_why(why, why_size, "dxilconv.dll not found (error %lu)",
               (unsigned long)GetLastError());
      if (ole != NULL)
         FreeLibrary(ole);
      return 0;
   }
   if (ole != NULL)
      mem_free = (gemm_co_task_mem_free)(void (*)(void))GetProcAddress(
         ole, "CoTaskMemFree");
   create = (gemm_dxc_create_instance)(void (*)(void))GetProcAddress(
      lib, "DxcCreateInstance");
   if (create == NULL) {
      gemm_why(why, why_size, "dxilconv.dll has no DxcCreateInstance");
      goto done;
   }
   hr = create(&gemm_clsid_dxbc_converter, &gemm_iid_dxbc_converter,
               (void **)&conv);
   if (FAILED(hr) || conv == NULL) {
      gemm_why(why, why_size,
               "dxilconv.dll DxcCreateInstance(DxbcConverter) failed: "
               "hr=0x%08lx",
               (unsigned long)hr);
      conv = NULL;
      goto done;
   }
   hr = conv->lpVtbl->Convert(conv, dxbc, (UINT32)dxbc_size, NULL, &out,
                              &out_size, &diag);
   if (FAILED(hr) || out == NULL) {
      gemm_why(why, why_size, "IDxbcConverter::Convert failed: hr=0x%08lx %.120ls",
               (unsigned long)hr, diag != NULL ? diag : L"");
      goto done;
   }
   if (!d3d12_test_dxbc_find_part(out, out_size, "DXIL", &part, &part_size) ||
       part_size < 24) {
      gemm_why(why, why_size,
               "IDxbcConverter::Convert wrote %u bytes without a DXIL part",
               (unsigned)out_size);
      goto done;
   }
   /* 部件按容器的对齐可能比程序长：只取程序头第 2 个双字给出的长度（运行时交给
    * 驱动的就是这么长）。 */
   {
      uint32_t dwords;

      memcpy(&dwords, part + 4, 4);
      if (dwords < 6 || dwords > part_size / 4) {
         gemm_why(why, why_size,
                  "DXIL part of %u bytes has a program of %u dwords", part_size,
                  (unsigned)dwords);
         goto done;
      }
      part_size = dwords * 4;
   }
   *dxil = malloc(part_size);
   if (*dxil == NULL) {
      gemm_why(why, why_size, "out of memory for %u DXIL bytes", part_size);
      goto done;
   }
   memcpy(*dxil, part, part_size);
   *dxil_size = part_size;
   ok = 1;

done:
   /* 没有 CoTaskMemFree 时不释放：单测进程随后退出。 */
   if (mem_free != NULL) {
      if (out != NULL)
         mem_free(out);
      if (diag != NULL)
         mem_free(diag);
   }
   if (conv != NULL)
      conv->lpVtbl->Release(conv);
   FreeLibrary(lib);
   if (ole != NULL)
      FreeLibrary(ole);
   return ok;
}

int
d3d12_test_gemm_build(struct d3d12_test_gemm *out, char *why, size_t why_size)
{
   unsigned i;

   memset(out, 0, sizeof(*out));
   gemm_why(why, why_size, "unknown");
   if (!gemm_compile_dxbc(&out->dxbc, &out->dxbc_size, why, why_size))
      return 0;
   if (!gemm_convert_dxil(out->dxbc, out->dxbc_size, &out->dxil,
                          &out->dxil_size, why, why_size)) {
      d3d12_test_gemm_free(out);
      return 0;
   }
   memcpy(out->hash, out->dxbc + 4, D3D12_TEST_GEMM_HASH_BYTES);
   for (i = 0; i < D3D12_TEST_GEMM_HASH_BYTES; i++)
      snprintf(out->hash_hex + 2 * i, 3, "%02x", out->hash[i]);
   gemm_why(why, why_size, "ok");
   return 1;
}

void
d3d12_test_gemm_free(struct d3d12_test_gemm *gemm)
{
   free(gemm->dxbc);
   free(gemm->dxil);
   memset(gemm, 0, sizeof(*gemm));
}
