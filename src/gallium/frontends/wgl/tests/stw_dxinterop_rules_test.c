/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * WGL_NV_DX_interop 的判定，主机单测。
 *
 * 判定头里的数据表与规范逐行对照，因此本文件的输入按规范原文抄写，不另行
 * 设想：
 *   - 两张 wgl.objtypes 表：WGL_NV_DX_interop 的 9 行与 WGL_NV_DX_interop2
 *     追加的 18 行，逐行写成 expected_rows。表外的组合由候选 GL 类型与全部
 *     D3D 资源类型的笛卡尔积穷举，要求只有表里的组合判过。
 *   - 规范示例代码用 GL_TEXTURE_2D_MULTISAMPLE 注册 IDirect3DSurface9，而
 *     表里没有这一项：本实现按表拒绝，单测单独判一次。
 *   - access 的 0、1、2 三个取值与表外的 3、0xFFFFFFFF。
 *   - 副本描述与复制方向：交换链后备缓冲与 D3D9Ex 的实测描述、D3D10 的全局句柄
 *     副本、立方体、深度模板、多重采样、不能作渲染目标的格式，以及三种 access
 *     与锁定、解锁的两个方向。
 *   - 暂存描述：开发板实测的 256 字节 D3D11 缓冲、65536 字节的缓冲、64×64×8
 *     的三维纹理与 256 点 9 级的一维纹理，D3D9 锁不住的缓冲与体积纹理，
 *     以及"未定"取值。
 *   - 错误码的名字：入口用到的错误码各判一次，另判一个表外的值。
 * 文档：GL-ZINK-DXI
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "stw_dxinterop_rules.h"

static int failures;
/* 已经执行过的检查条数。每项测试各印一次，末行之前印总数：同一组测试被调两遍
 * 时条数翻倍，日志里当场看得出来。 */
static unsigned checks;

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      checks++;                                                                \
      if (!(cond)) {                                                           \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                           \
         printf(__VA_ARGS__);                                                  \
         printf("\n");                                                         \
         failures++;                                                           \
      }                                                                        \
   } while (0)

/* 运行一项测试并印出它用掉的检查条数。 */
static void
run_test(const char *name, void (*test)(void))
{
   const unsigned before = checks;

   test();
   printf("stw_dxinterop_rules_test: test %-18s checks=%u\n", name,
          checks - before);
}

/* 规范两张表的全部行。table 只用来说明行来自哪一张表。 */
struct expected_row {
   unsigned table;
   GLenum gl_type;
   enum stw_dxinterop_dx_kind dx_kind;
};

static const struct expected_row expected_rows[] = {
   /* WGL_NV_DX_interop 的 wgl.objtypes 表 */
   { STW_DXINTEROP_OBJTYPE_TABLE_INTEROP, GL_TEXTURE_2D,
     STW_DXINTEROP_DX_D3D9_SURFACE },
   { STW_DXINTEROP_OBJTYPE_TABLE_INTEROP, GL_TEXTURE_2D,
     STW_DXINTEROP_DX_D3D9_TEXTURE },
   { STW_DXINTEROP_OBJTYPE_TABLE_INTEROP, GL_TEXTURE_3D,
     STW_DXINTEROP_DX_D3D9_VOLUME_TEXTURE },
   { STW_DXINTEROP_OBJTYPE_TABLE_INTEROP, GL_TEXTURE_CUBE_MAP,
     STW_DXINTEROP_DX_D3D9_CUBE_TEXTURE },
   { STW_DXINTEROP_OBJTYPE_TABLE_INTEROP, GL_TEXTURE_RECTANGLE,
     STW_DXINTEROP_DX_D3D9_SURFACE },
   { STW_DXINTEROP_OBJTYPE_TABLE_INTEROP, GL_TEXTURE_RECTANGLE,
     STW_DXINTEROP_DX_D3D9_TEXTURE },
   { STW_DXINTEROP_OBJTYPE_TABLE_INTEROP, GL_RENDERBUFFER,
     STW_DXINTEROP_DX_D3D9_SURFACE },
   { STW_DXINTEROP_OBJTYPE_TABLE_INTEROP, GL_NONE,
     STW_DXINTEROP_DX_D3D9_INDEX_BUFFER },
   { STW_DXINTEROP_OBJTYPE_TABLE_INTEROP, GL_NONE,
     STW_DXINTEROP_DX_D3D9_VERTEX_BUFFER },

   /* WGL_NV_DX_interop2 追加的 wgl.objtypes 表 */
   { STW_DXINTEROP_OBJTYPE_TABLE_INTEROP2, GL_TEXTURE_1D,
     STW_DXINTEROP_DX_D3D10_TEXTURE1D },
   { STW_DXINTEROP_OBJTYPE_TABLE_INTEROP2, GL_TEXTURE_1D,
     STW_DXINTEROP_DX_D3D11_TEXTURE1D },
   { STW_DXINTEROP_OBJTYPE_TABLE_INTEROP2, GL_TEXTURE_1D_ARRAY,
     STW_DXINTEROP_DX_D3D10_TEXTURE1D },
   { STW_DXINTEROP_OBJTYPE_TABLE_INTEROP2, GL_TEXTURE_1D_ARRAY,
     STW_DXINTEROP_DX_D3D11_TEXTURE1D },
   { STW_DXINTEROP_OBJTYPE_TABLE_INTEROP2, GL_TEXTURE_2D,
     STW_DXINTEROP_DX_D3D10_TEXTURE2D },
   { STW_DXINTEROP_OBJTYPE_TABLE_INTEROP2, GL_TEXTURE_2D,
     STW_DXINTEROP_DX_D3D11_TEXTURE2D },
   { STW_DXINTEROP_OBJTYPE_TABLE_INTEROP2, GL_TEXTURE_2D_ARRAY,
     STW_DXINTEROP_DX_D3D10_TEXTURE2D },
   { STW_DXINTEROP_OBJTYPE_TABLE_INTEROP2, GL_TEXTURE_2D_ARRAY,
     STW_DXINTEROP_DX_D3D11_TEXTURE2D },
   { STW_DXINTEROP_OBJTYPE_TABLE_INTEROP2, GL_TEXTURE_3D,
     STW_DXINTEROP_DX_D3D10_TEXTURE3D },
   { STW_DXINTEROP_OBJTYPE_TABLE_INTEROP2, GL_TEXTURE_3D,
     STW_DXINTEROP_DX_D3D11_TEXTURE3D },
   { STW_DXINTEROP_OBJTYPE_TABLE_INTEROP2, GL_TEXTURE_CUBE_MAP,
     STW_DXINTEROP_DX_D3D10_TEXTURE2D },
   { STW_DXINTEROP_OBJTYPE_TABLE_INTEROP2, GL_TEXTURE_CUBE_MAP,
     STW_DXINTEROP_DX_D3D11_TEXTURE2D },
   { STW_DXINTEROP_OBJTYPE_TABLE_INTEROP2, GL_TEXTURE_RECTANGLE,
     STW_DXINTEROP_DX_D3D10_TEXTURE2D },
   { STW_DXINTEROP_OBJTYPE_TABLE_INTEROP2, GL_TEXTURE_RECTANGLE,
     STW_DXINTEROP_DX_D3D11_TEXTURE2D },
   { STW_DXINTEROP_OBJTYPE_TABLE_INTEROP2, GL_RENDERBUFFER,
     STW_DXINTEROP_DX_D3D10_TEXTURE2D },
   { STW_DXINTEROP_OBJTYPE_TABLE_INTEROP2, GL_RENDERBUFFER,
     STW_DXINTEROP_DX_D3D11_TEXTURE2D },
   { STW_DXINTEROP_OBJTYPE_TABLE_INTEROP2, GL_NONE,
     STW_DXINTEROP_DX_D3D10_BUFFER },
   { STW_DXINTEROP_OBJTYPE_TABLE_INTEROP2, GL_NONE,
     STW_DXINTEROP_DX_D3D11_BUFFER },
};

#define EXPECTED_ROW_COUNT \
   ((unsigned)(sizeof(expected_rows) / sizeof(expected_rows[0])))

/* 候选 GL 类型：表里的 8 个，加上表外的一个真实类型与一个非 GL 值。 */
static const GLenum candidate_gl_types[] = {
   GL_NONE,
   GL_TEXTURE_1D,
   GL_TEXTURE_1D_ARRAY,
   GL_TEXTURE_2D,
   GL_TEXTURE_2D_ARRAY,
   GL_TEXTURE_3D,
   GL_TEXTURE_CUBE_MAP,
   GL_TEXTURE_RECTANGLE,
   GL_RENDERBUFFER,
   GL_TEXTURE_2D_MULTISAMPLE,
   0x1234u,
};

/* 候选 D3D 资源类型：全部 14 个，加上未定值。 */
static const enum stw_dxinterop_dx_kind candidate_dx_kinds[] = {
   STW_DXINTEROP_DX_UNKNOWN,
   STW_DXINTEROP_DX_D3D9_SURFACE,
   STW_DXINTEROP_DX_D3D9_TEXTURE,
   STW_DXINTEROP_DX_D3D9_CUBE_TEXTURE,
   STW_DXINTEROP_DX_D3D9_VOLUME_TEXTURE,
   STW_DXINTEROP_DX_D3D9_VERTEX_BUFFER,
   STW_DXINTEROP_DX_D3D9_INDEX_BUFFER,
   STW_DXINTEROP_DX_D3D10_TEXTURE1D,
   STW_DXINTEROP_DX_D3D10_TEXTURE2D,
   STW_DXINTEROP_DX_D3D10_TEXTURE3D,
   STW_DXINTEROP_DX_D3D10_BUFFER,
   STW_DXINTEROP_DX_D3D11_TEXTURE1D,
   STW_DXINTEROP_DX_D3D11_TEXTURE2D,
   STW_DXINTEROP_DX_D3D11_TEXTURE3D,
   STW_DXINTEROP_DX_D3D11_BUFFER,
};

/* 期望值表里是否有这一组。 */
static bool
expected_pair(GLenum gl_type, enum stw_dxinterop_dx_kind dx_kind)
{
   for (unsigned i = 0; i < EXPECTED_ROW_COUNT; i++) {
      if (expected_rows[i].gl_type == gl_type &&
          expected_rows[i].dx_kind == dx_kind)
         return true;
   }

   return false;
}

/* 行数与每张表的行数：规范的表是 9 行与 18 行，共 27 行。 */
static void
test_row_count(void)
{
   unsigned interop = 0;
   unsigned interop2 = 0;

   CHECK(stw_dxinterop_objtype_row_count() == 27,
         "row count %u != 27", stw_dxinterop_objtype_row_count());
   CHECK(EXPECTED_ROW_COUNT == 27, "expected rows %u != 27",
         EXPECTED_ROW_COUNT);

   for (unsigned i = 0; i < EXPECTED_ROW_COUNT; i++) {
      if (expected_rows[i].table == STW_DXINTEROP_OBJTYPE_TABLE_INTEROP)
         interop++;
      else if (expected_rows[i].table == STW_DXINTEROP_OBJTYPE_TABLE_INTEROP2)
         interop2++;
   }

   CHECK(interop == 9, "WGL_NV_DX_interop rows %u != 9", interop);
   CHECK(interop2 == 18, "WGL_NV_DX_interop2 rows %u != 18", interop2);
}

/* 判定头里的表与规范的表逐行相同：期望的每一行都判过，表里的每一行都在
 * 期望里，行数与表的归属也相同。 */
static void
test_table_rows(void)
{
   for (unsigned i = 0; i < EXPECTED_ROW_COUNT; i++) {
      CHECK(stw_dxinterop_objtype_ok(expected_rows[i].gl_type,
                                     expected_rows[i].dx_kind),
            "row %u: %s x %s is not accepted",
            i, stw_dxinterop_gl_type_name(expected_rows[i].gl_type),
            stw_dxinterop_dx_kind_name(expected_rows[i].dx_kind));
   }

   for (unsigned i = 0; i < stw_dxinterop_objtype_row_count(); i++) {
      unsigned table = 0;
      GLenum gl_type = 0;
      enum stw_dxinterop_dx_kind dx_kind = STW_DXINTEROP_DX_UNKNOWN;

      CHECK(stw_dxinterop_objtype_row(i, &table, &gl_type, &dx_kind),
            "row %u cannot be read", i);
      CHECK(expected_pair(gl_type, dx_kind),
            "row %u: %s x %s is not in the specification",
            i, stw_dxinterop_gl_type_name(gl_type),
            stw_dxinterop_dx_kind_name(dx_kind));

      /* 表里的每一行的 GL 类型必须有名，资源类型必须属于某一版 D3D。 */
      CHECK(stw_dxinterop_gl_type_name(gl_type) != NULL,
            "row %u: GL type 0x%04X has no name", i, (unsigned)gl_type);
      CHECK(stw_dxinterop_dx_kind_api(dx_kind) != STW_DXINTEROP_API_NONE,
            "row %u: D3D kind %s belongs to no API", i,
            stw_dxinterop_dx_kind_name(dx_kind));
   }
}

/* 笛卡尔积穷举：只有规范表里的组合判过。 */
static void
test_all_pairs(void)
{
   for (unsigned g = 0; g < sizeof(candidate_gl_types) / sizeof(candidate_gl_types[0]);
        g++) {
      for (unsigned d = 0;
           d < sizeof(candidate_dx_kinds) / sizeof(candidate_dx_kinds[0]); d++) {
         GLenum gl_type = candidate_gl_types[g];
         enum stw_dxinterop_dx_kind dx_kind = candidate_dx_kinds[d];
         bool accepted = stw_dxinterop_objtype_ok(gl_type, dx_kind);
         bool expected = expected_pair(gl_type, dx_kind);

         CHECK(accepted == expected, "GL type 0x%04X x %s: accepted=%d, expected=%d",
               (unsigned)gl_type, stw_dxinterop_dx_kind_name(dx_kind),
               (int)accepted, (int)expected);
      }
   }
}

/* 规范示例代码用 GL_TEXTURE_2D_MULTISAMPLE 注册 IDirect3DSurface9，而
 * wgl.objtypes 表里没有这一项：本实现按表拒绝。 */
static void
test_spec_example(void)
{
   CHECK(!stw_dxinterop_objtype_ok(GL_TEXTURE_2D_MULTISAMPLE,
                                   STW_DXINTEROP_DX_D3D9_SURFACE),
         "GL_TEXTURE_2D_MULTISAMPLE x IDirect3DSurface9 must be rejected");
   CHECK(stw_dxinterop_gl_type_name(GL_TEXTURE_2D_MULTISAMPLE) == NULL,
         "GL_TEXTURE_2D_MULTISAMPLE must not have a name");
   CHECK(!stw_dxinterop_objtype_gl_known(GL_TEXTURE_2D_MULTISAMPLE),
         "GL_TEXTURE_2D_MULTISAMPLE must not be a known type");
}

/* 表里的 8 个 GL 类型都有名字；表外的不算。 */
static void
test_gl_type_names(void)
{
   static const struct {
      GLenum gl_type;
      const char *name;
   } rows[] = {
      { GL_NONE, "GL_NONE" },
      { GL_TEXTURE_1D, "GL_TEXTURE_1D" },
      { GL_TEXTURE_1D_ARRAY, "GL_TEXTURE_1D_ARRAY" },
      { GL_TEXTURE_2D, "GL_TEXTURE_2D" },
      { GL_TEXTURE_2D_ARRAY, "GL_TEXTURE_2D_ARRAY" },
      { GL_TEXTURE_3D, "GL_TEXTURE_3D" },
      { GL_TEXTURE_CUBE_MAP, "GL_TEXTURE_CUBE_MAP" },
      { GL_TEXTURE_RECTANGLE, "GL_TEXTURE_RECTANGLE" },
      { GL_RENDERBUFFER, "GL_RENDERBUFFER" },
   };

   for (unsigned i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
      const char *name = stw_dxinterop_gl_type_name(rows[i].gl_type);

      CHECK(name != NULL && strcmp(name, rows[i].name) == 0,
            "GL type 0x%04X: name=%s, expected %s", (unsigned)rows[i].gl_type,
            name != NULL ? name : "(null)", rows[i].name);
      CHECK(stw_dxinterop_objtype_gl_known(rows[i].gl_type),
            "GL type 0x%04X must be known", (unsigned)rows[i].gl_type);
   }

   CHECK(stw_dxinterop_gl_type_name(0x1234u) == NULL,
         "0x1234 must not have a GL type name");
   CHECK(!stw_dxinterop_objtype_gl_known(0x1234u), "0x1234 must not be known");
}

/* 每个资源类型都属于一版 D3D；未定值不属于任何一版。 */
static void
test_dx_kind_api(void)
{
   static const struct {
      enum stw_dxinterop_dx_kind kind;
      enum stw_dxinterop_api api;
      const char *name;
   } rows[] = {
      { STW_DXINTEROP_DX_UNKNOWN, STW_DXINTEROP_API_NONE, NULL },
      { STW_DXINTEROP_DX_D3D9_SURFACE, STW_DXINTEROP_API_D3D9EX,
        "IDirect3DSurface9" },
      { STW_DXINTEROP_DX_D3D9_TEXTURE, STW_DXINTEROP_API_D3D9EX,
        "IDirect3DTexture9" },
      { STW_DXINTEROP_DX_D3D9_CUBE_TEXTURE, STW_DXINTEROP_API_D3D9EX,
        "IDirect3DCubeTexture9" },
      { STW_DXINTEROP_DX_D3D9_VOLUME_TEXTURE, STW_DXINTEROP_API_D3D9EX,
        "IDirect3DVolumeTexture9" },
      { STW_DXINTEROP_DX_D3D9_VERTEX_BUFFER, STW_DXINTEROP_API_D3D9EX,
        "IDirect3DVertexBuffer9" },
      { STW_DXINTEROP_DX_D3D9_INDEX_BUFFER, STW_DXINTEROP_API_D3D9EX,
        "IDirect3DIndexBuffer9" },
      { STW_DXINTEROP_DX_D3D10_TEXTURE1D, STW_DXINTEROP_API_D3D10,
        "ID3D10Texture1D" },
      { STW_DXINTEROP_DX_D3D10_TEXTURE2D, STW_DXINTEROP_API_D3D10,
        "ID3D10Texture2D" },
      { STW_DXINTEROP_DX_D3D10_TEXTURE3D, STW_DXINTEROP_API_D3D10,
        "ID3D10Texture3D" },
      { STW_DXINTEROP_DX_D3D10_BUFFER, STW_DXINTEROP_API_D3D10, "ID3D10Buffer" },
      { STW_DXINTEROP_DX_D3D11_TEXTURE1D, STW_DXINTEROP_API_D3D11,
        "ID3D11Texture1D" },
      { STW_DXINTEROP_DX_D3D11_TEXTURE2D, STW_DXINTEROP_API_D3D11,
        "ID3D11Texture2D" },
      { STW_DXINTEROP_DX_D3D11_TEXTURE3D, STW_DXINTEROP_API_D3D11,
        "ID3D11Texture3D" },
      { STW_DXINTEROP_DX_D3D11_BUFFER, STW_DXINTEROP_API_D3D11, "ID3D11Buffer" },
   };

   for (unsigned i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
      CHECK(stw_dxinterop_dx_kind_api(rows[i].kind) == rows[i].api,
            "%s: api=%s, expected %s", stw_dxinterop_dx_kind_name(rows[i].kind),
            stw_dxinterop_api_name(stw_dxinterop_dx_kind_api(rows[i].kind)),
            stw_dxinterop_api_name(rows[i].api));

      if (rows[i].name != NULL) {
         const char *name = stw_dxinterop_dx_kind_name(rows[i].kind);

         CHECK(name != NULL && strcmp(name, rows[i].name) == 0,
               "kind %d: name=%s, expected %s", (int)rows[i].kind,
               name != NULL ? name : "(null)", rows[i].name);
      }
   }
}

/* access 的三个取值与表外的取值。 */
static void
test_access(void)
{
   static const struct {
      GLenum access;
      enum stw_dxinterop_access expected;
      const char *name;
   } rows[] = {
      { 0, STW_DXINTEROP_ACCESS_READ_ONLY, "WGL_ACCESS_READ_ONLY_NV" },
      { 1, STW_DXINTEROP_ACCESS_READ_WRITE, "WGL_ACCESS_READ_WRITE_NV" },
      { 2, STW_DXINTEROP_ACCESS_WRITE_DISCARD, "WGL_ACCESS_WRITE_DISCARD_NV" },
   };

   /* wglext.h 的取值必须与规范的三个取值相同 */
   CHECK(WGL_ACCESS_READ_ONLY_NV == 0x0000, "WGL_ACCESS_READ_ONLY_NV=%#x",
         WGL_ACCESS_READ_ONLY_NV);
   CHECK(WGL_ACCESS_READ_WRITE_NV == 0x0001, "WGL_ACCESS_READ_WRITE_NV=%#x",
         WGL_ACCESS_READ_WRITE_NV);
   CHECK(WGL_ACCESS_WRITE_DISCARD_NV == 0x0002,
         "WGL_ACCESS_WRITE_DISCARD_NV=%#x", WGL_ACCESS_WRITE_DISCARD_NV);

   for (unsigned i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
      enum stw_dxinterop_access decoded = STW_DXINTEROP_ACCESS_NONE;

      CHECK(stw_dxinterop_access_decode(rows[i].access, &decoded),
            "access 0x%X must be accepted", (unsigned)rows[i].access);
      CHECK(decoded == rows[i].expected, "access 0x%X: decoded=%d, expected=%d",
            (unsigned)rows[i].access, (int)decoded, (int)rows[i].expected);
      CHECK(strcmp(stw_dxinterop_access_name(decoded), rows[i].name) == 0,
            "access 0x%X: name=%s, expected %s", (unsigned)rows[i].access,
            stw_dxinterop_access_name(decoded), rows[i].name);
   }

   static const GLenum rejected[] = { 3, 0xFFFFFFFFu };

   for (unsigned i = 0; i < sizeof(rejected) / sizeof(rejected[0]); i++) {
      enum stw_dxinterop_access decoded = STW_DXINTEROP_ACCESS_READ_WRITE;

      CHECK(!stw_dxinterop_access_decode(rejected[i], &decoded),
            "access 0x%X must be rejected", (unsigned)rejected[i]);
   }
}

/* 错误码的名字。 */
static void
test_error_names(void)
{
   static const struct {
      DWORD error;
      const char *name;
   } rows[] = {
      { ERROR_INVALID_HANDLE, "ERROR_INVALID_HANDLE" },
      { ERROR_INVALID_PARAMETER, "ERROR_INVALID_PARAMETER" },
      { ERROR_INVALID_DATA, "ERROR_INVALID_DATA" },
      { ERROR_NOT_SUPPORTED, "ERROR_NOT_SUPPORTED" },
      { ERROR_OPEN_FAILED, "ERROR_OPEN_FAILED" },
      { ERROR_BUSY, "ERROR_BUSY" },
      { ERROR_LOCK_FAILED, "ERROR_LOCK_FAILED" },
      { ERROR_NOT_LOCKED, "ERROR_NOT_LOCKED" },
      { ERROR_NOT_ENOUGH_MEMORY, "ERROR_NOT_ENOUGH_MEMORY" },
   };

   for (unsigned i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
      CHECK(strcmp(stw_dxinterop_error_name(rows[i].error), rows[i].name) == 0,
            "error %lu: name=%s, expected %s", (unsigned long)rows[i].error,
            stw_dxinterop_error_name(rows[i].error), rows[i].name);
   }

   CHECK(strcmp(stw_dxinterop_error_name(0xDEADu), "unknown") == 0,
         "0xDEAD: name=%s, expected unknown",
         stw_dxinterop_error_name(0xDEADu));
}

/* DXGI_FORMAT 到 pipe_format：期望值逐行照
 * src/gallium/frontends/d3d10umd/Format.cpp 的 FormatTranslate 抄写
 * （Format.cpp 第 77～331 行），不另行推导。判定头不包含 mesa 的 util 头（单测
 * 目标取不到 pipe/p_format.h），格式值写成 STW_DXINTEROP_FORMAT_*，与
 * PIPE_FORMAT_* 同名同值，由 stw_ext_dxinterop.c 的 static_assert 对齐。本项目
 * D3D 用户态驱动能共享的颜色格式（rk3588gpu-win/docs/d3d-umd/resources/shared-resources/
 * design.md 第 75、109 行列出的六个）都在这张表里：B8G8R8A8_UNORM、
 * B8G8R8X8_UNORM、R8G8B8A8_UNORM 与三个 _SRGB 变体、R16G16B16A16_FLOAT、
 * R10G10B10A2_UNORM。视频格式在那边回 PIPE_FORMAT_NONE，这里同样期望 NONE。 */
static void
test_dxgi_formats(void)
{
   static const struct {
      unsigned dxgi;
      enum stw_dxinterop_format expected;
      bool depth;
      const char *note;
   } rows[] = {
      { DXGI_FORMAT_UNKNOWN, STW_DXINTEROP_FORMAT_NONE, false,
        "FormatTranslate 的 default：表里没有的格式回 NONE" },
      { DXGI_FORMAT_B8G8R8A8_UNORM, STW_DXINTEROP_FORMAT_B8G8R8A8_UNORM, false,
        "dwm 共享面的格式（DXGI 值 87，开发板实测）" },
      { DXGI_FORMAT_B8G8R8X8_UNORM, STW_DXINTEROP_FORMAT_B8G8R8X8_UNORM, false,
        "可扫描的四个 RGB 之一" },
      { DXGI_FORMAT_R8G8B8A8_UNORM, STW_DXINTEROP_FORMAT_R8G8B8A8_UNORM, false,
        "交换链后备缓冲的格式（DXGI 值 28，电脑实测）" },
      { DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, STW_DXINTEROP_FORMAT_R8G8B8A8_SRGB, false,
        "_SRGB 变体（DXGI 值 29）" },
      { DXGI_FORMAT_B8G8R8A8_UNORM_SRGB, STW_DXINTEROP_FORMAT_B8G8R8A8_SRGB, false,
        "_SRGB 变体（DXGI 值 91）" },
      { DXGI_FORMAT_B8G8R8X8_UNORM_SRGB, STW_DXINTEROP_FORMAT_B8G8R8X8_SRGB, false,
        "_SRGB 变体（DXGI 值 93）" },
      { DXGI_FORMAT_R16G16B16A16_FLOAT, STW_DXINTEROP_FORMAT_R16G16B16A16_FLOAT, false,
        "可显示清单里的 16 位浮点" },
      { DXGI_FORMAT_R10G10B10A2_UNORM, STW_DXINTEROP_FORMAT_R10G10B10A2_UNORM, false,
        "可显示清单里的 10 位（DXGI 值 24）" },
      { DXGI_FORMAT_R10G10B10A2_TYPELESS, STW_DXINTEROP_FORMAT_R10G10B10A2_UNORM, false,
        "TYPELESS 按同族有类型格式" },
      { DXGI_FORMAT_R10G10B10A2_UINT, STW_DXINTEROP_FORMAT_R10G10B10A2_UINT, false, "" },
      { DXGI_FORMAT_R10G10B10_XR_BIAS_A2_UNORM, STW_DXINTEROP_FORMAT_R10G10B10A2_UNORM,
        false, "XR_BIAS 落同一格" },
      { DXGI_FORMAT_R32G32B32A32_FLOAT, STW_DXINTEROP_FORMAT_R32G32B32A32_FLOAT, false,
        "" },
      { DXGI_FORMAT_R32G32B32A32_TYPELESS, STW_DXINTEROP_FORMAT_R32G32B32A32_UINT, false,
        "32 位 UNORM 族没有对应格式，映到 UINT" },
      { DXGI_FORMAT_R16_TYPELESS, STW_DXINTEROP_FORMAT_R16_UNORM, false,
        "浅层资源取颜色解释" },
      { DXGI_FORMAT_R16_TYPELESS, STW_DXINTEROP_FORMAT_Z16_UNORM, true,
        "深度资源取深度解释" },
      { DXGI_FORMAT_R32_TYPELESS, STW_DXINTEROP_FORMAT_R32_FLOAT, false, "" },
      { DXGI_FORMAT_R32_TYPELESS, STW_DXINTEROP_FORMAT_Z32_FLOAT, true, "" },
      { DXGI_FORMAT_D32_FLOAT, STW_DXINTEROP_FORMAT_Z32_FLOAT, false, "" },
      { DXGI_FORMAT_D24_UNORM_S8_UINT, STW_DXINTEROP_FORMAT_Z24_UNORM_S8_UINT, false,
        "" },
      { DXGI_FORMAT_D16_UNORM, STW_DXINTEROP_FORMAT_Z16_UNORM, false, "" },
      { DXGI_FORMAT_R24G8_TYPELESS, STW_DXINTEROP_FORMAT_Z24_UNORM_S8_UINT, false, "" },
      { DXGI_FORMAT_D32_FLOAT_S8X24_UINT, STW_DXINTEROP_FORMAT_Z32_FLOAT_S8X24_UINT,
        false, "" },
      { DXGI_FORMAT_R9G9B9E5_SHAREDEXP, STW_DXINTEROP_FORMAT_R9G9B9E5_FLOAT, false, "" },
      { DXGI_FORMAT_R11G11B10_FLOAT, STW_DXINTEROP_FORMAT_R11G11B10_FLOAT, false, "" },
      { DXGI_FORMAT_BC1_UNORM, STW_DXINTEROP_FORMAT_DXT1_RGBA, false, "" },
      { DXGI_FORMAT_BC1_UNORM_SRGB, STW_DXINTEROP_FORMAT_DXT1_SRGBA, false, "" },
      { DXGI_FORMAT_BC7_UNORM, STW_DXINTEROP_FORMAT_BPTC_RGBA_UNORM, false, "" },
      { DXGI_FORMAT_BC7_UNORM_SRGB, STW_DXINTEROP_FORMAT_BPTC_SRGBA, false, "" },
      { DXGI_FORMAT_BC6H_SF16, STW_DXINTEROP_FORMAT_BPTC_RGB_FLOAT, false, "" },
      { DXGI_FORMAT_BC4_SNORM, STW_DXINTEROP_FORMAT_RGTC1_SNORM, false, "" },
      { DXGI_FORMAT_B5G6R5_UNORM, STW_DXINTEROP_FORMAT_B5G6R5_UNORM, false, "" },
      { DXGI_FORMAT_B5G5R5A1_UNORM, STW_DXINTEROP_FORMAT_B5G5R5A1_UNORM, false, "" },
      { DXGI_FORMAT_B4G4R4A4_UNORM, STW_DXINTEROP_FORMAT_B4G4R4A4_UNORM, false, "" },
      { DXGI_FORMAT_A8_UNORM, STW_DXINTEROP_FORMAT_A8_UNORM, false, "" },
      /* 四种视频格式：Format.cpp 的 default 回 STW_DXINTEROP_FORMAT_NONE。 */
      { DXGI_FORMAT_NV12, STW_DXINTEROP_FORMAT_NONE, false, "视频格式" },
      { DXGI_FORMAT_P010, STW_DXINTEROP_FORMAT_NONE, false, "视频格式" },
      { DXGI_FORMAT_YUY2, STW_DXINTEROP_FORMAT_NONE, false, "视频格式" },
      { DXGI_FORMAT_AYUV, STW_DXINTEROP_FORMAT_NONE, false, "视频格式" },
   };

   for (unsigned i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
      enum stw_dxinterop_format got =
         stw_dxinterop_format_from_dxgi(rows[i].dxgi, rows[i].depth);

      /* 期望值见 Format.cpp；note 说明这一行的用途。 */
      CHECK(got == rows[i].expected,
            "DXGI format %u (depth=%d): format=%u, expected %u (%s)",
            rows[i].dxgi, (int)rows[i].depth, (unsigned)got,
            (unsigned)rows[i].expected, rows[i].note);
   }

   /* 表里每一行都能按自己的 dxgi 查到同一个 pipe_format，且 dxgi 不重复。 */
   for (unsigned i = 0; i < STW_DXINTEROP_DXGI_FORMAT_COUNT; i++) {
      const struct stw_dxinterop_format_row *row = &stw_dxinterop_dxgi_formats[i];

      CHECK(stw_dxinterop_format_from_dxgi(row->dxgi, false) == row->format,
            "table row %u: DXGI format %u maps to %u, expected %u", i, row->dxgi,
            (unsigned)stw_dxinterop_format_from_dxgi(row->dxgi, false),
            (unsigned)row->format);
      for (unsigned j = i + 1; j < STW_DXINTEROP_DXGI_FORMAT_COUNT; j++) {
         CHECK(row->dxgi != stw_dxinterop_dxgi_formats[j].dxgi,
               "DXGI format %u is listed twice (rows %u and %u)", row->dxgi, i,
               j);
      }
   }
}

/* D3DFORMAT 经 D3D9Alloc.h 的 format_to_dxgi 再走同一张表。期望值照
 * src/gallium/frontends/d3d10umd/d3d9/D3D9Alloc.h 第 123～140 行抄写。 */
static void
test_d3d9_formats(void)
{
   static const struct {
      unsigned d3d9;
      enum stw_dxinterop_format expected;
   } rows[] = {
      { D3DFMT_A8R8G8B8, STW_DXINTEROP_FORMAT_B8G8R8A8_UNORM },
      { D3DFMT_X8R8G8B8, STW_DXINTEROP_FORMAT_B8G8R8X8_UNORM },
      { D3DFMT_A8B8G8R8, STW_DXINTEROP_FORMAT_R8G8B8A8_UNORM },
      { D3DFMT_A16B16G16R16, STW_DXINTEROP_FORMAT_R16G16B16A16_UNORM },
      { D3DFMT_R5G6B5, STW_DXINTEROP_FORMAT_B5G6R5_UNORM },
      { D3DFMT_A1R5G5B5, STW_DXINTEROP_FORMAT_B5G5R5A1_UNORM },
      { D3DFMT_A4R4G4B4, STW_DXINTEROP_FORMAT_B4G4R4A4_UNORM },
      { D3DFMT_A8, STW_DXINTEROP_FORMAT_A8_UNORM },
      { D3DFMT_A2B10G10R10, STW_DXINTEROP_FORMAT_R10G10B10A2_UNORM },
      { D3DFMT_D24S8, STW_DXINTEROP_FORMAT_Z24_UNORM_S8_UINT },
      { D3DFMT_D16, STW_DXINTEROP_FORMAT_Z16_UNORM },
      { D3DFMT_D32F_LOCKABLE, STW_DXINTEROP_FORMAT_Z32_FLOAT },
      { D3DFMT_UNKNOWN, STW_DXINTEROP_FORMAT_NONE },
   };

   for (unsigned i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
      enum stw_dxinterop_format got = stw_dxinterop_format_from_d3d9(rows[i].d3d9);

      CHECK(got == rows[i].expected, "D3DFORMAT %u: format=%u, expected %u",
            rows[i].d3d9, (unsigned)got, (unsigned)rows[i].expected);
   }

   /* 规范的例子（D3D9 后端用 A8R8G8B8）与 A8R8G8B8、X8R8G8B8 两个映射必须对得上。 */
   CHECK(stw_dxinterop_format_from_d3d9(D3DFMT_A8R8G8B8) ==
            STW_DXINTEROP_FORMAT_B8G8R8A8_UNORM,
         "D3DFMT_A8R8G8B8 must map to STW_DXINTEROP_FORMAT_B8G8R8A8_UNORM");
   CHECK(stw_dxinterop_format_from_d3d9(D3DFMT_X8R8G8B8) ==
            STW_DXINTEROP_FORMAT_B8G8R8X8_UNORM,
         "D3DFMT_X8R8G8B8 must map to STW_DXINTEROP_FORMAT_B8G8R8X8_UNORM");
}

/* D3D11 与 D3D10 的二维纹理描述，字段直接写测试用例的值。 */
static struct stw_dxinterop_desc
desc_11_texture2d(unsigned format, unsigned width, unsigned height,
                  unsigned array_size, unsigned mip_levels, unsigned samples,
                  unsigned bind, unsigned misc, unsigned usage)
{
   struct stw_dxinterop_desc desc;

   memset(&desc, 0, sizeof(desc));
   desc.api = STW_DXINTEROP_API_D3D11;
   desc.kind = STW_DXINTEROP_DX_D3D11_TEXTURE2D;
   desc.format = format;
   desc.width = width;
   desc.height = height;
   desc.depth = 1;
   desc.array_size = array_size;
   desc.mip_levels = mip_levels;
   desc.sample_count = samples;
   desc.bind_flags = bind;
   desc.misc_flags = misc;
   desc.usage = usage;
   desc.pool = STW_DXINTEROP_POOL_DEFAULT;
   return desc;
}

struct classify_case {
   const char *name;
   struct stw_dxinterop_desc desc;
   GLenum gl_type;
   enum stw_dxinterop_access access;
   bool ok;
   enum stw_dxinterop_route route;
   enum stw_dxinterop_handle handle;
   enum stw_dxinterop_reason reason;
   DWORD error;
   enum stw_dxinterop_format format;
};

/* 判定的用例。前三组的输入取自开发板或电脑的实测描述，其余按 SDK 的枚举
 * 取值构造：
 *   - dwm 共享面：1920×1080 B8G8R8A8_UNORM、MiscFlags 0x2，开发板实测，
 *     rk3588gpu-win/docs/d3d-umd/resources/shared-resources/platform.md 第 30 行；DDI 的杂项
 *     与绑定换成 API 描述（BindFlags = SHADER_RESOURCE | RENDER_TARGET）。
 *   - 交换链后备缓冲：fmt=28、bind=0x20、misc=0x0、usage=0，电脑实测的
 *     GLP-DXENV 读数（开发板会话 0 取不到，待控制台会话复核）。 */
static void
test_classify(void)
{
   const unsigned srv_rt = STW_DXINTEROP_BIND_SHADER_RESOURCE |
                           STW_DXINTEROP_BIND_RENDER_TARGET;
   static const struct classify_case cases[] = {
      { "dwm shared surface, MiscFlags=SHARED, 1920x1080 B8G8R8A8_UNORM",
        { .api = STW_DXINTEROP_API_D3D11,
          .kind = STW_DXINTEROP_DX_D3D11_TEXTURE2D,
          .format = DXGI_FORMAT_B8G8R8A8_UNORM,
          .width = 1920, .height = 1080, .depth = 1, .array_size = 1,
          .mip_levels = 1, .sample_count = 1,
          .bind_flags = STW_DXINTEROP_BIND_SHADER_RESOURCE |
                        STW_DXINTEROP_BIND_RENDER_TARGET,
          .misc_flags = STW_DXINTEROP_MISC_SHARED,
          .usage = STW_DXINTEROP_USAGE_DEFAULT,
          .pool = STW_DXINTEROP_POOL_DEFAULT },
        GL_TEXTURE_2D, STW_DXINTEROP_ACCESS_WRITE_DISCARD,
        true, STW_DXINTEROP_ROUTE_ZERO_COPY, STW_DXINTEROP_HANDLE_KMT,
        STW_DXINTEROP_REASON_NONE, ERROR_SUCCESS,
        STW_DXINTEROP_FORMAT_B8G8R8A8_UNORM },
      { "swap-chain back buffer, fmt=28 bind=0x20 misc=0 usage=0",
        { .api = STW_DXINTEROP_API_D3D11,
          .kind = STW_DXINTEROP_DX_D3D11_TEXTURE2D,
          .format = DXGI_FORMAT_R8G8B8A8_UNORM,
          .width = 1920, .height = 1080, .depth = 1, .array_size = 1,
          .mip_levels = 1, .sample_count = 1,
          .bind_flags = STW_DXINTEROP_BIND_RENDER_TARGET,
          .misc_flags = 0, .usage = STW_DXINTEROP_USAGE_DEFAULT,
          .pool = STW_DXINTEROP_POOL_DEFAULT },
        GL_TEXTURE_2D, STW_DXINTEROP_ACCESS_READ_WRITE,
        true, STW_DXINTEROP_ROUTE_COPY, STW_DXINTEROP_HANDLE_NONE,
        STW_DXINTEROP_REASON_NONE, ERROR_SUCCESS,
        STW_DXINTEROP_FORMAT_R8G8B8A8_UNORM },
      { "2D texture with SHARED_NTHANDLE | SHARED_KEYEDMUTEX, 1 mip",
        { .api = STW_DXINTEROP_API_D3D11,
          .kind = STW_DXINTEROP_DX_D3D11_TEXTURE2D,
          .format = DXGI_FORMAT_R8G8B8A8_UNORM,
          .width = 64, .height = 64, .depth = 1, .array_size = 1,
          .mip_levels = 1, .sample_count = 1,
          .bind_flags = STW_DXINTEROP_BIND_SHADER_RESOURCE,
          .misc_flags = STW_DXINTEROP_MISC_SHARED_NTHANDLE |
                        STW_DXINTEROP_MISC_SHARED_KEYEDMUTEX,
          .usage = STW_DXINTEROP_USAGE_DEFAULT,
          .pool = STW_DXINTEROP_POOL_DEFAULT },
        GL_TEXTURE_2D, STW_DXINTEROP_ACCESS_READ_ONLY,
        true, STW_DXINTEROP_ROUTE_ZERO_COPY, STW_DXINTEROP_HANDLE_NT,
        STW_DXINTEROP_REASON_NONE, ERROR_SUCCESS,
        STW_DXINTEROP_FORMAT_R8G8B8A8_UNORM },
      { "USAGE_DYNAMIC 2D texture",
        { .api = STW_DXINTEROP_API_D3D11,
          .kind = STW_DXINTEROP_DX_D3D11_TEXTURE2D,
          .format = DXGI_FORMAT_R8G8B8A8_UNORM,
          .width = 64, .height = 64, .depth = 1, .array_size = 1,
          .mip_levels = 1, .sample_count = 1,
          .bind_flags = STW_DXINTEROP_BIND_SHADER_RESOURCE,
          .misc_flags = 0, .usage = 2u /* D3D11_USAGE_DYNAMIC */,
          .pool = STW_DXINTEROP_POOL_DEFAULT },
        GL_TEXTURE_2D, STW_DXINTEROP_ACCESS_READ_WRITE,
        false, STW_DXINTEROP_ROUTE_NONE, STW_DXINTEROP_HANDLE_NONE,
        STW_DXINTEROP_REASON_USAGE, ERROR_OPEN_FAILED, STW_DXINTEROP_FORMAT_NONE },
      { "sample count 4, no shared flag",
        { .api = STW_DXINTEROP_API_D3D11,
          .kind = STW_DXINTEROP_DX_D3D11_TEXTURE2D,
          .format = DXGI_FORMAT_R8G8B8A8_UNORM,
          .width = 64, .height = 64, .depth = 1, .array_size = 1,
          .mip_levels = 1, .sample_count = 4,
          .bind_flags = STW_DXINTEROP_BIND_RENDER_TARGET,
          .misc_flags = 0, .usage = STW_DXINTEROP_USAGE_DEFAULT,
          .pool = STW_DXINTEROP_POOL_DEFAULT },
        GL_TEXTURE_2D, STW_DXINTEROP_ACCESS_READ_WRITE,
        false, STW_DXINTEROP_ROUTE_NONE, STW_DXINTEROP_HANDLE_NONE,
        STW_DXINTEROP_REASON_SAMPLES, ERROR_OPEN_FAILED, STW_DXINTEROP_FORMAT_NONE },
      { "DXGI_FORMAT_UNKNOWN",
        { .api = STW_DXINTEROP_API_D3D11,
          .kind = STW_DXINTEROP_DX_D3D11_TEXTURE2D,
          .format = DXGI_FORMAT_UNKNOWN,
          .width = 64, .height = 64, .depth = 1, .array_size = 1,
          .mip_levels = 1, .sample_count = 1,
          .bind_flags = STW_DXINTEROP_BIND_SHADER_RESOURCE,
          .misc_flags = 0, .usage = STW_DXINTEROP_USAGE_DEFAULT,
          .pool = STW_DXINTEROP_POOL_DEFAULT },
        GL_TEXTURE_2D, STW_DXINTEROP_ACCESS_READ_WRITE,
        false, STW_DXINTEROP_ROUTE_NONE, STW_DXINTEROP_HANDLE_NONE,
        STW_DXINTEROP_REASON_FORMAT, ERROR_OPEN_FAILED, STW_DXINTEROP_FORMAT_NONE },
      { "D3D11_RESOURCE_DIMENSION_UNKNOWN",
        { .api = STW_DXINTEROP_API_NONE,
          .kind = STW_DXINTEROP_DX_UNKNOWN,
          .format = DXGI_FORMAT_R8G8B8A8_UNORM,
          .width = 64, .height = 64, .depth = 1, .array_size = 1,
          .mip_levels = 1, .sample_count = 1,
          .bind_flags = 0, .misc_flags = 0,
          .usage = STW_DXINTEROP_USAGE_DEFAULT,
          .pool = STW_DXINTEROP_POOL_DEFAULT },
        GL_TEXTURE_2D, STW_DXINTEROP_ACCESS_READ_WRITE,
        false, STW_DXINTEROP_ROUTE_NONE, STW_DXINTEROP_HANDLE_NONE,
        STW_DXINTEROP_REASON_KIND, ERROR_OPEN_FAILED, STW_DXINTEROP_FORMAT_NONE },
      { "GL_TEXTURE_2D with 6 layers",
        { .api = STW_DXINTEROP_API_D3D11,
          .kind = STW_DXINTEROP_DX_D3D11_TEXTURE2D,
          .format = DXGI_FORMAT_R8G8B8A8_UNORM,
          .width = 64, .height = 64, .depth = 1, .array_size = 6,
          .mip_levels = 1, .sample_count = 1,
          .bind_flags = STW_DXINTEROP_BIND_SHADER_RESOURCE,
          .misc_flags = 0, .usage = STW_DXINTEROP_USAGE_DEFAULT,
          .pool = STW_DXINTEROP_POOL_DEFAULT },
        GL_TEXTURE_2D, STW_DXINTEROP_ACCESS_READ_WRITE,
        false, STW_DXINTEROP_ROUTE_NONE, STW_DXINTEROP_HANDLE_NONE,
        STW_DXINTEROP_REASON_SHAPE, ERROR_INVALID_DATA, STW_DXINTEROP_FORMAT_NONE },
      { "GL_TEXTURE_RECTANGLE with 2 mips",
        { .api = STW_DXINTEROP_API_D3D11,
          .kind = STW_DXINTEROP_DX_D3D11_TEXTURE2D,
          .format = DXGI_FORMAT_R8G8B8A8_UNORM,
          .width = 64, .height = 64, .depth = 1, .array_size = 1,
          .mip_levels = 2, .sample_count = 1,
          .bind_flags = STW_DXINTEROP_BIND_SHADER_RESOURCE,
          .misc_flags = 0, .usage = STW_DXINTEROP_USAGE_DEFAULT,
          .pool = STW_DXINTEROP_POOL_DEFAULT },
        GL_TEXTURE_RECTANGLE, STW_DXINTEROP_ACCESS_READ_WRITE,
        false, STW_DXINTEROP_ROUTE_NONE, STW_DXINTEROP_HANDLE_NONE,
        STW_DXINTEROP_REASON_SHAPE, ERROR_INVALID_DATA, STW_DXINTEROP_FORMAT_NONE },
      { "GL_TEXTURE_CUBE_MAP without the cube flag",
        { .api = STW_DXINTEROP_API_D3D11,
          .kind = STW_DXINTEROP_DX_D3D11_TEXTURE2D,
          .format = DXGI_FORMAT_R8G8B8A8_UNORM,
          .width = 64, .height = 64, .depth = 1, .array_size = 6,
          .mip_levels = 1, .sample_count = 1,
          .bind_flags = STW_DXINTEROP_BIND_SHADER_RESOURCE,
          .misc_flags = 0, .usage = STW_DXINTEROP_USAGE_DEFAULT,
          .pool = STW_DXINTEROP_POOL_DEFAULT },
        GL_TEXTURE_CUBE_MAP, STW_DXINTEROP_ACCESS_READ_WRITE,
        false, STW_DXINTEROP_ROUTE_NONE, STW_DXINTEROP_HANDLE_NONE,
        STW_DXINTEROP_REASON_SHAPE, ERROR_INVALID_DATA, STW_DXINTEROP_FORMAT_NONE },
      { "cube texture without shared flag -> copy",
        { .api = STW_DXINTEROP_API_D3D11,
          .kind = STW_DXINTEROP_DX_D3D11_TEXTURE2D,
          .format = DXGI_FORMAT_R8G8B8A8_UNORM,
          .width = 64, .height = 64, .depth = 1, .array_size = 6,
          .mip_levels = 1, .sample_count = 1,
          .bind_flags = STW_DXINTEROP_BIND_SHADER_RESOURCE,
          .misc_flags = STW_DXINTEROP_MISC_TEXTURECUBE,
          .usage = STW_DXINTEROP_USAGE_DEFAULT,
          .pool = STW_DXINTEROP_POOL_DEFAULT },
        GL_TEXTURE_CUBE_MAP, STW_DXINTEROP_ACCESS_READ_ONLY,
        true, STW_DXINTEROP_ROUTE_COPY, STW_DXINTEROP_HANDLE_NONE,
        STW_DXINTEROP_REASON_NONE, ERROR_SUCCESS,
        STW_DXINTEROP_FORMAT_R8G8B8A8_UNORM },
      { "GL_TEXTURE_3D x ID3D11Texture2D is not in wgl.objtypes",
        { .api = STW_DXINTEROP_API_D3D11,
          .kind = STW_DXINTEROP_DX_D3D11_TEXTURE2D,
          .format = DXGI_FORMAT_R8G8B8A8_UNORM,
          .width = 64, .height = 64, .depth = 1, .array_size = 1,
          .mip_levels = 1, .sample_count = 1,
          .bind_flags = STW_DXINTEROP_BIND_SHADER_RESOURCE,
          .misc_flags = 0, .usage = STW_DXINTEROP_USAGE_DEFAULT,
          .pool = STW_DXINTEROP_POOL_DEFAULT },
        GL_TEXTURE_3D, STW_DXINTEROP_ACCESS_READ_WRITE,
        false, STW_DXINTEROP_ROUTE_NONE, STW_DXINTEROP_HANDLE_NONE,
        STW_DXINTEROP_REASON_GL_TYPE, ERROR_INVALID_DATA, STW_DXINTEROP_FORMAT_NONE },
      { "GL_RENDERBUFFER x ID3D11Texture3D is not in wgl.objtypes",
        { .api = STW_DXINTEROP_API_D3D11,
          .kind = STW_DXINTEROP_DX_D3D11_TEXTURE3D,
          .format = DXGI_FORMAT_R8G8B8A8_UNORM,
          .width = 64, .height = 64, .depth = 4, .array_size = 1,
          .mip_levels = 1, .sample_count = 1,
          .bind_flags = STW_DXINTEROP_BIND_SHADER_RESOURCE,
          .misc_flags = 0, .usage = STW_DXINTEROP_USAGE_DEFAULT,
          .pool = STW_DXINTEROP_POOL_DEFAULT },
        GL_RENDERBUFFER, STW_DXINTEROP_ACCESS_READ_WRITE,
        false, STW_DXINTEROP_ROUTE_NONE, STW_DXINTEROP_HANDLE_NONE,
        STW_DXINTEROP_REASON_GL_TYPE, ERROR_INVALID_DATA, STW_DXINTEROP_FORMAT_NONE },
      { "D3D11 buffer -> staging",
        { .api = STW_DXINTEROP_API_D3D11,
          .kind = STW_DXINTEROP_DX_D3D11_BUFFER,
          .format = DXGI_FORMAT_UNKNOWN,
          .width = 4096, .height = 1, .depth = 1, .array_size = 1,
          .mip_levels = 1, .sample_count = 1,
          .bind_flags = 0x1u /* D3D11_BIND_VERTEX_BUFFER */,
          .misc_flags = 0, .usage = STW_DXINTEROP_USAGE_DEFAULT,
          .pool = STW_DXINTEROP_POOL_DEFAULT },
        GL_NONE, STW_DXINTEROP_ACCESS_WRITE_DISCARD,
        true, STW_DXINTEROP_ROUTE_STAGING, STW_DXINTEROP_HANDLE_NONE,
        STW_DXINTEROP_REASON_NONE, ERROR_SUCCESS, STW_DXINTEROP_FORMAT_NONE },
      { "D3D11 1D texture -> staging",
        { .api = STW_DXINTEROP_API_D3D11,
          .kind = STW_DXINTEROP_DX_D3D11_TEXTURE1D,
          .format = DXGI_FORMAT_R8G8B8A8_UNORM,
          .width = 256, .height = 1, .depth = 1, .array_size = 1,
          .mip_levels = 1, .sample_count = 1,
          .bind_flags = STW_DXINTEROP_BIND_SHADER_RESOURCE,
          .misc_flags = 0, .usage = STW_DXINTEROP_USAGE_DEFAULT,
          .pool = STW_DXINTEROP_POOL_DEFAULT },
        GL_TEXTURE_1D, STW_DXINTEROP_ACCESS_READ_WRITE,
        true, STW_DXINTEROP_ROUTE_STAGING, STW_DXINTEROP_HANDLE_NONE,
        STW_DXINTEROP_REASON_NONE, ERROR_SUCCESS,
        STW_DXINTEROP_FORMAT_R8G8B8A8_UNORM },
      { "D3D11 3D texture -> staging",
        { .api = STW_DXINTEROP_API_D3D11,
          .kind = STW_DXINTEROP_DX_D3D11_TEXTURE3D,
          .format = DXGI_FORMAT_R8G8B8A8_UNORM,
          .width = 64, .height = 64, .depth = 16, .array_size = 1,
          .mip_levels = 1, .sample_count = 1,
          .bind_flags = STW_DXINTEROP_BIND_SHADER_RESOURCE,
          .misc_flags = 0, .usage = STW_DXINTEROP_USAGE_DEFAULT,
          .pool = STW_DXINTEROP_POOL_DEFAULT },
        GL_TEXTURE_3D, STW_DXINTEROP_ACCESS_READ_WRITE,
        true, STW_DXINTEROP_ROUTE_STAGING, STW_DXINTEROP_HANDLE_NONE,
        STW_DXINTEROP_REASON_NONE, ERROR_SUCCESS,
        STW_DXINTEROP_FORMAT_R8G8B8A8_UNORM },
      { "D3D9Ex render-target surface with a share handle",
        { .api = STW_DXINTEROP_API_D3D9EX,
          .kind = STW_DXINTEROP_DX_D3D9_SURFACE,
          .format = D3DFMT_A8R8G8B8,
          .width = 1920, .height = 1080, .depth = 1, .array_size = 1,
          .mip_levels = 1, .sample_count = 1,
          .bind_flags = 0,
          .usage = STW_DXINTEROP_D3DUSAGE_RENDERTARGET,
          .pool = STW_DXINTEROP_POOL_DEFAULT,
          .lockable = false, .has_share_handle = true },
        GL_TEXTURE_2D, STW_DXINTEROP_ACCESS_READ_WRITE,
        true, STW_DXINTEROP_ROUTE_ZERO_COPY, STW_DXINTEROP_HANDLE_KMT,
        STW_DXINTEROP_REASON_NONE, ERROR_SUCCESS,
        STW_DXINTEROP_FORMAT_B8G8R8A8_UNORM },
      { "the same D3D9Ex surface without a share handle -> copy",
        { .api = STW_DXINTEROP_API_D3D9EX,
          .kind = STW_DXINTEROP_DX_D3D9_SURFACE,
          .format = D3DFMT_A8R8G8B8,
          .width = 1920, .height = 1080, .depth = 1, .array_size = 1,
          .mip_levels = 1, .sample_count = 1,
          .bind_flags = 0,
          .usage = STW_DXINTEROP_D3DUSAGE_RENDERTARGET,
          .pool = STW_DXINTEROP_POOL_DEFAULT,
          .lockable = false, .has_share_handle = false },
        GL_TEXTURE_2D, STW_DXINTEROP_ACCESS_READ_WRITE,
        true, STW_DXINTEROP_ROUTE_COPY, STW_DXINTEROP_HANDLE_NONE,
        STW_DXINTEROP_REASON_NONE, ERROR_SUCCESS,
        STW_DXINTEROP_FORMAT_B8G8R8A8_UNORM },
      { "D3DPOOL_MANAGED D3D9 texture",
        { .api = STW_DXINTEROP_API_D3D9EX,
          .kind = STW_DXINTEROP_DX_D3D9_TEXTURE,
          .format = D3DFMT_A8R8G8B8,
          .width = 256, .height = 256, .depth = 1, .array_size = 1,
          .mip_levels = 1, .sample_count = 1,
          .bind_flags = 0, .usage = 0, .pool = D3DPOOL_MANAGED,
          .lockable = true, .has_share_handle = true },
        GL_TEXTURE_2D, STW_DXINTEROP_ACCESS_READ_WRITE,
        false, STW_DXINTEROP_ROUTE_NONE, STW_DXINTEROP_HANDLE_NONE,
        STW_DXINTEROP_REASON_POOL, ERROR_OPEN_FAILED, STW_DXINTEROP_FORMAT_NONE },
      { "lockable D3D9 offscreen surface in D3DPOOL_DEFAULT",
        { .api = STW_DXINTEROP_API_D3D9EX,
          .kind = STW_DXINTEROP_DX_D3D9_SURFACE,
          .format = D3DFMT_A8R8G8B8,
          .width = 256, .height = 256, .depth = 1, .array_size = 1,
          .mip_levels = 1, .sample_count = 1,
          .bind_flags = 0, .usage = D3DUSAGE_DYNAMIC,
          .pool = STW_DXINTEROP_POOL_DEFAULT,
          .lockable = true, .has_share_handle = true },
        GL_TEXTURE_2D, STW_DXINTEROP_ACCESS_READ_WRITE,
        false, STW_DXINTEROP_ROUTE_NONE, STW_DXINTEROP_HANDLE_NONE,
        STW_DXINTEROP_REASON_LOCKABLE, ERROR_OPEN_FAILED, STW_DXINTEROP_FORMAT_NONE },
      { "D3DFMT_UNKNOWN",
        { .api = STW_DXINTEROP_API_D3D9EX,
          .kind = STW_DXINTEROP_DX_D3D9_TEXTURE,
          .format = D3DFMT_UNKNOWN,
          .width = 256, .height = 256, .depth = 1, .array_size = 1,
          .mip_levels = 1, .sample_count = 1,
          .bind_flags = 0, .usage = 0, .pool = STW_DXINTEROP_POOL_DEFAULT,
          .lockable = false, .has_share_handle = true },
        GL_TEXTURE_2D, STW_DXINTEROP_ACCESS_READ_WRITE,
        false, STW_DXINTEROP_ROUTE_NONE, STW_DXINTEROP_HANDLE_NONE,
        STW_DXINTEROP_REASON_FORMAT, ERROR_OPEN_FAILED, STW_DXINTEROP_FORMAT_NONE },
      /* 这一条只判路线：暂存路线本身收体积纹理。注册阶段还会用
       * stw_dxinterop_staging_plan_make 判锁不锁得住，下面这个 lockable=false 的
       * 体积纹理到注册阶段按 STAGING_LOCKABLE 拒绝，拒绝用例见 test_staging_plan。 */
      { "D3D9 volume texture -> staging (route only; registration refuses it "
        "when not lockable)",
        { .api = STW_DXINTEROP_API_D3D9EX,
          .kind = STW_DXINTEROP_DX_D3D9_VOLUME_TEXTURE,
          .format = D3DFMT_A8R8G8B8,
          .width = 32, .height = 32, .depth = 8, .array_size = 1,
          .mip_levels = 1, .sample_count = 1,
          .bind_flags = 0, .usage = 0, .pool = STW_DXINTEROP_POOL_DEFAULT,
          .lockable = false, .has_share_handle = false },
        GL_TEXTURE_3D, STW_DXINTEROP_ACCESS_READ_WRITE,
        true, STW_DXINTEROP_ROUTE_STAGING, STW_DXINTEROP_HANDLE_NONE,
        STW_DXINTEROP_REASON_NONE, ERROR_SUCCESS,
        STW_DXINTEROP_FORMAT_B8G8R8A8_UNORM },
      { "access was not decoded to one of the three values",
        { .api = STW_DXINTEROP_API_D3D11,
          .kind = STW_DXINTEROP_DX_D3D11_TEXTURE2D,
          .format = DXGI_FORMAT_B8G8R8A8_UNORM,
          .width = 1920, .height = 1080, .depth = 1, .array_size = 1,
          .mip_levels = 1, .sample_count = 1,
          .bind_flags = STW_DXINTEROP_BIND_SHADER_RESOURCE,
          .misc_flags = STW_DXINTEROP_MISC_SHARED,
          .usage = STW_DXINTEROP_USAGE_DEFAULT,
          .pool = STW_DXINTEROP_POOL_DEFAULT },
        GL_TEXTURE_2D, STW_DXINTEROP_ACCESS_NONE,
        false, STW_DXINTEROP_ROUTE_NONE, STW_DXINTEROP_HANDLE_NONE,
        STW_DXINTEROP_REASON_ACCESS, ERROR_INVALID_DATA, STW_DXINTEROP_FORMAT_NONE },
   };

   for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      struct stw_dxinterop_route_plan plan;
      bool ok = stw_dxinterop_classify(&cases[i].desc, cases[i].gl_type,
                                       cases[i].access, &plan);

      CHECK(ok == cases[i].ok, "case %u (%s): ok=%d, expected %d", i,
            cases[i].name, (int)ok, (int)cases[i].ok);
      CHECK(plan.route == cases[i].route, "case %u (%s): route=%s, expected %s",
            i, cases[i].name, stw_dxinterop_route_name(plan.route),
            stw_dxinterop_route_name(cases[i].route));
      CHECK(plan.handle == cases[i].handle,
            "case %u (%s): handle=%s, expected %s", i, cases[i].name,
            stw_dxinterop_handle_name(plan.handle),
            stw_dxinterop_handle_name(cases[i].handle));
      CHECK(plan.reason == cases[i].reason,
            "case %u (%s): reason=%s, expected %s", i, cases[i].name,
            stw_dxinterop_reason_name(plan.reason),
            stw_dxinterop_reason_name(cases[i].reason));
      CHECK(plan.error == cases[i].error, "case %u (%s): error=%lu, expected %lu",
            i, cases[i].name, (unsigned long)plan.error,
            (unsigned long)cases[i].error);
      if (cases[i].ok)
         CHECK(plan.format == cases[i].format, "case %u (%s): format=%u",
               i, cases[i].name, (unsigned)plan.format);
      CHECK(plan.levels == (cases[i].desc.mip_levels > 0
                               ? cases[i].desc.mip_levels
                               : 1),
            "case %u (%s): levels=%u", i, cases[i].name, plan.levels);
   }

   /* 两种共享标志同时给时 NT 句柄优先：全局句柄不能用于带 mip 的纹理，
    * 带 NT 位说明应用要的是 NT 句柄。 */
   {
      struct stw_dxinterop_desc desc = desc_11_texture2d(
         DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64, 1, 4, 1, srv_rt,
         STW_DXINTEROP_MISC_SHARED | STW_DXINTEROP_MISC_SHARED_NTHANDLE,
         STW_DXINTEROP_USAGE_DEFAULT);
      struct stw_dxinterop_route_plan plan;

      CHECK(stw_dxinterop_classify(&desc, GL_TEXTURE_2D,
                                   STW_DXINTEROP_ACCESS_READ_WRITE, &plan),
            "SHARED|SHARED_NTHANDLE with 4 mips must be accepted");
      CHECK(plan.handle == STW_DXINTEROP_HANDLE_NT,
            "SHARED_NTHANDLE must win over SHARED");
   }

   /* 资源由另一版 D3D 建立时拒绝：描述里的 api 与资源类型对不上。 */
   {
      struct stw_dxinterop_desc desc = desc_11_texture2d(
         DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64, 1, 1, 1, srv_rt,
         STW_DXINTEROP_MISC_SHARED, STW_DXINTEROP_USAGE_DEFAULT);
      struct stw_dxinterop_route_plan plan;

      desc.api = STW_DXINTEROP_API_D3D10;
      CHECK(!stw_dxinterop_classify(&desc, GL_TEXTURE_2D,
                                    STW_DXINTEROP_ACCESS_READ_WRITE, &plan),
            "a D3D11 kind with a D3D10 api must be rejected");
      CHECK(plan.reason == STW_DXINTEROP_REASON_API,
            "reason=%s, expected the API mismatch",
            stw_dxinterop_reason_name(plan.reason));
   }
}

/* D3D10 的二维纹理描述。D3D10_TEXTURE2D_DESC 的字段与 D3D11 同名，MiscFlags 的
 * 取值不同：d3d10.h 只有 SHARED（0x2）与 SHARED_KEYEDMUTEX（0x10），没有
 * SHARED_NTHANDLE。 */
static struct stw_dxinterop_desc
desc_10_texture2d(unsigned format, unsigned width, unsigned height,
                  unsigned array_size, unsigned mip_levels, unsigned samples,
                  unsigned bind, unsigned misc, unsigned usage)
{
   struct stw_dxinterop_desc desc =
      desc_11_texture2d(format, width, height, array_size, mip_levels, samples,
                        bind, misc, usage);

   desc.api = STW_DXINTEROP_API_D3D10;
   desc.kind = STW_DXINTEROP_DX_D3D10_TEXTURE2D;
   return desc;
}

/* D3D9 资源的描述，字段直接写测试用例的值。 */
static struct stw_dxinterop_desc
desc_9(enum stw_dxinterop_dx_kind kind, unsigned format, unsigned width,
       unsigned height, unsigned levels, unsigned usage, bool has_share_handle)
{
   struct stw_dxinterop_desc desc;

   memset(&desc, 0, sizeof(desc));
   desc.api = STW_DXINTEROP_API_D3D9EX;
   desc.kind = kind;
   desc.format = format;
   desc.width = width;
   desc.height = height;
   desc.depth = 1;
   desc.array_size = kind == STW_DXINTEROP_DX_D3D9_CUBE_TEXTURE ? 6 : 1;
   desc.mip_levels = levels;
   desc.sample_count = 1;
   desc.usage = usage;
   desc.pool = STW_DXINTEROP_POOL_DEFAULT;
   desc.lockable = false;
   desc.has_share_handle = has_share_handle;
   return desc;
}

/* 副本描述。前几组用实测与按 SDK 枚举构造的输入，D3D9 的两组用电脑实测的
 * DevCaps2 位：
 *   - 交换链后备缓冲：1920×1080、fmt=28（DXGI_FORMAT_R8G8B8A8_UNORM）、
 *     bind=0x20（RENDER_TARGET）、misc=0、usage=0，电脑实测的 GLP-DXENV 读数
 *     （开发板会话 0 取不到交换链，待控制台会话复核）。
 *   - D3D9Ex 的 stretch_from_tex=1 是电脑实测的 GLP-DXENV 读数；开发板会话 0
 *     建不了 D3D9Ex，待控制台会话复核。取不到这一位时按 0 传，纹理表面在
 *     注册阶段拒绝。 */
static void
test_copy_plan(void)
{
   const unsigned srv_rt = STW_DXINTEROP_BIND_SHADER_RESOURCE |
                           STW_DXINTEROP_BIND_RENDER_TARGET;
   struct stw_dxinterop_desc desc;
   struct stw_dxinterop_copy_plan plan;

   /* 交换链后备缓冲：逐字段核对副本描述。 */
   desc = desc_11_texture2d(DXGI_FORMAT_R8G8B8A8_UNORM, 1920, 1080, 1, 1, 1,
                            STW_DXINTEROP_BIND_RENDER_TARGET, 0,
                            STW_DXINTEROP_USAGE_DEFAULT);
   CHECK(stw_dxinterop_copy_plan_make(&desc, true, &plan),
         "the back buffer copy must be accepted");
   CHECK(plan.op == STW_DXINTEROP_COPY_OP_RESOURCE,
         "op=%d, expected CopyResource", (int)plan.op);
   CHECK(!plan.cube, "the back buffer is not a cube");
   CHECK(plan.format == DXGI_FORMAT_R8G8B8A8_UNORM, "format=%u, expected 28",
         plan.format);
   CHECK(plan.width == 1920 && plan.height == 1080, "size=%ux%u, expected 1920x1080",
         plan.width, plan.height);
   CHECK(plan.array_size == 1, "array_size=%u, expected 1", plan.array_size);
   CHECK(plan.mip_levels == 1, "mip_levels=%u, expected 1", plan.mip_levels);
   CHECK(plan.sample_count == 1, "sample_count=%u, expected 1", plan.sample_count);
   CHECK(plan.bind_flags == srv_rt, "bind_flags=0x%X, expected 0x%X",
         plan.bind_flags, srv_rt);
   CHECK(plan.misc_flags == (STW_DXINTEROP_MISC_SHARED |
                             STW_DXINTEROP_MISC_SHARED_NTHANDLE),
         "misc_flags=0x%X, expected SHARED | SHARED_NTHANDLE", plan.misc_flags);
   CHECK(plan.usage == STW_DXINTEROP_USAGE_DEFAULT, "usage=%u, expected DEFAULT",
         plan.usage);
   CHECK(plan.subresources == 1, "subresources=%u, expected 1",
         plan.subresources);
   CHECK(plan.reason == STW_DXINTEROP_REASON_NONE && plan.error == ERROR_SUCCESS,
         "reason=%s, expected none", stw_dxinterop_reason_name(plan.reason));

   /* 立方体 64×64、7 级：副本按 6 层二维数组建，不带 TEXTURECUBE，每级每层
    * 各复制一次。 */
   desc = desc_11_texture2d(DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64, 6, 7, 1, srv_rt,
                            STW_DXINTEROP_MISC_TEXTURECUBE,
                            STW_DXINTEROP_USAGE_DEFAULT);
   CHECK(stw_dxinterop_copy_plan_make(&desc, true, &plan),
         "the cube copy must be accepted");
   CHECK(plan.op == STW_DXINTEROP_COPY_OP_SUBRESOURCE,
         "op=%d, expected CopySubresourceRegion", (int)plan.op);
   CHECK(plan.cube, "the cube flag must be recorded");
   CHECK(plan.array_size == 6, "array_size=%u, expected 6", plan.array_size);
   CHECK(plan.mip_levels == 7, "mip_levels=%u, expected 7", plan.mip_levels);
   CHECK((plan.misc_flags & STW_DXINTEROP_MISC_TEXTURECUBE) == 0,
         "the copy must not carry TEXTURECUBE (misc=0x%X)", plan.misc_flags);
   CHECK(plan.misc_flags == (STW_DXINTEROP_MISC_SHARED |
                             STW_DXINTEROP_MISC_SHARED_NTHANDLE),
         "misc_flags=0x%X, expected SHARED | SHARED_NTHANDLE", plan.misc_flags);
   CHECK(plan.subresources == 42, "subresources=%u, expected 42 (6 layers x 7 levels)",
         plan.subresources);

   /* 深度模板：拒绝。 */
   desc = desc_11_texture2d(DXGI_FORMAT_D24_UNORM_S8_UINT, 64, 64, 1, 1, 1,
                            STW_DXINTEROP_BIND_DEPTH_STENCIL, 0,
                            STW_DXINTEROP_USAGE_DEFAULT);
   CHECK(!stw_dxinterop_copy_plan_make(&desc, true, &plan),
         "a depth-stencil copy must be refused");
   CHECK(plan.op == STW_DXINTEROP_COPY_OP_NONE, "op=%d, expected none",
         (int)plan.op);
   CHECK(plan.reason == STW_DXINTEROP_REASON_DEPTH, "reason=%s, expected DEPTH",
         stw_dxinterop_reason_name(plan.reason));
   CHECK(plan.error == ERROR_OPEN_FAILED, "error=%lu, expected ERROR_OPEN_FAILED",
         (unsigned long)plan.error);

   /* 多重采样：拒绝。 */
   desc = desc_11_texture2d(DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64, 1, 1, 4, srv_rt,
                            0, STW_DXINTEROP_USAGE_DEFAULT);
   CHECK(!stw_dxinterop_copy_plan_make(&desc, true, &plan),
         "a multisampled copy must be refused");
   CHECK(plan.reason == STW_DXINTEROP_REASON_SAMPLES,
         "reason=%s, expected SAMPLES", stw_dxinterop_reason_name(plan.reason));

   /* BC1_UNORM 不能作渲染目标：绑定只留 SHADER_RESOURCE。 */
   desc = desc_11_texture2d(DXGI_FORMAT_BC1_UNORM, 64, 64, 1, 1, 1,
                            STW_DXINTEROP_BIND_SHADER_RESOURCE, 0,
                            STW_DXINTEROP_USAGE_DEFAULT);
   CHECK(stw_dxinterop_copy_plan_make(&desc, true, &plan),
         "the BC1 copy must be accepted");
   CHECK(plan.bind_flags == STW_DXINTEROP_BIND_SHADER_RESOURCE,
         "bind_flags=0x%X, expected only SHADER_RESOURCE", plan.bind_flags);

   /* D3D10 的非立方体、带 mip 二维纹理：d3d10.h 没有 SHARED_NTHANDLE，副本只用
    * SHARED 取全局句柄（KMT），MiscFlags 不带 NTHANDLE。 */
   desc = desc_10_texture2d(DXGI_FORMAT_R8G8B8A8_UNORM, 256, 256, 1, 4, 1, srv_rt,
                            STW_DXINTEROP_MISC_SHARED,
                            STW_DXINTEROP_USAGE_DEFAULT);
   CHECK(stw_dxinterop_copy_plan_make(&desc, true, &plan),
         "a D3D10 2D texture copy must be accepted");
   CHECK(plan.op == STW_DXINTEROP_COPY_OP_RESOURCE,
         "op=%d, expected CopyResource", (int)plan.op);
   CHECK(plan.cube == false, "a D3D10 2D texture copy is not a cube");
   CHECK(plan.mip_levels == 4, "mip_levels=%u, expected 4", plan.mip_levels);
   CHECK(plan.misc_flags == STW_DXINTEROP_MISC_SHARED,
         "misc_flags=0x%X, expected SHARED only (d3d10.h has no "
         "SHARED_NTHANDLE)",
         plan.misc_flags);
   CHECK((plan.misc_flags & STW_DXINTEROP_MISC_SHARED_NTHANDLE) == 0,
         "a D3D10 copy must not ask for an NT handle (misc=0x%X)",
         plan.misc_flags);
   CHECK(plan.bind_flags == srv_rt, "bind_flags=0x%X, expected 0x%X",
         plan.bind_flags, srv_rt);
   CHECK(plan.usage == STW_DXINTEROP_USAGE_DEFAULT, "usage=%u, expected DEFAULT",
         plan.usage);
   CHECK(plan.subresources == 1, "subresources=%u, expected 1",
         plan.subresources);

   /* D3D9Ex 渲染目标表面：两张表面都是渲染目标，允许表的 RT→RT 一行；不是纹
    * 理表面，不要求 DevCaps2 的位。 */
   desc = desc_9(STW_DXINTEROP_DX_D3D9_SURFACE, D3DFMT_A8R8G8B8, 1920, 1080, 1,
                 STW_DXINTEROP_D3DUSAGE_RENDERTARGET, false);
   CHECK(stw_dxinterop_copy_plan_make(&desc, false, &plan),
         "a render-target surface copy must be accepted without DevCaps2");
   CHECK(plan.op == STW_DXINTEROP_COPY_OP_STRETCH_RECT,
         "op=%d, expected StretchRect", (int)plan.op);
   CHECK(plan.usage == STW_DXINTEROP_D3DUSAGE_RENDERTARGET,
         "usage=0x%X, expected D3DUSAGE_RENDERTARGET", plan.usage);
   CHECK(plan.bind_flags == srv_rt,
         "bind_flags=0x%X, the imported copy must be a render target and a "
         "sampler source",
         plan.bind_flags);
   CHECK(plan.subresources == 1, "subresources=%u, expected 1",
         plan.subresources);

   /* 同一张表面换成渲染目标纹理：没有 DevCaps2 的位时拒绝，有此位时允许。取不到
    * D3DCAPS9 与取到但没有这一位都判 CAPS_FAILED，取值由副本模块分别写。 */
   desc = desc_9(STW_DXINTEROP_DX_D3D9_TEXTURE, D3DFMT_A8R8G8B8, 256, 256, 3,
                 STW_DXINTEROP_D3DUSAGE_RENDERTARGET, false);
   CHECK(!stw_dxinterop_copy_plan_make(&desc, false, &plan),
         "an RT texture copy must be refused without "
         "D3DDEVCAPS2_CAN_STRETCHRECT_FROM_TEXTURES");
   CHECK(plan.reason == STW_DXINTEROP_REASON_CAPS_FAILED,
         "reason=%s, expected CAPS_FAILED",
         stw_dxinterop_reason_name(plan.reason));
   CHECK(plan.error == ERROR_OPEN_FAILED, "error=%lu, expected ERROR_OPEN_FAILED",
         (unsigned long)plan.error);

   desc = desc_9(STW_DXINTEROP_DX_D3D9_TEXTURE, D3DFMT_A8R8G8B8, 256, 256, 3,
                 STW_DXINTEROP_D3DUSAGE_RENDERTARGET, false);
   CHECK(stw_dxinterop_copy_plan_make(&desc, true, &plan),
         "an RT texture copy must be accepted with the DevCaps2 bit (PC measured "
         "stretch_from_tex=1)");
   CHECK(plan.subresources == 3, "subresources=%u, expected 3 (one per level)",
         plan.subresources);

   /* 压缩格式：StretchRect 的两侧都不能是压缩表面。 */
   desc = desc_9(STW_DXINTEROP_DX_D3D9_TEXTURE, D3DFMT_DXT1, 64, 64, 1,
                 STW_DXINTEROP_D3DUSAGE_RENDERTARGET, false);
   CHECK(!stw_dxinterop_copy_plan_make(&desc, true, &plan),
         "a compressed RT texture copy must be refused");
   CHECK(plan.reason == STW_DXINTEROP_REASON_COPY_COMBINATION,
         "reason=%s, expected COPY_COMBINATION",
         stw_dxinterop_reason_name(plan.reason));

   /* D3D9Ex 立方体：副本按六个面各建一个表面才能复制，本版本不做。 */
   desc = desc_9(STW_DXINTEROP_DX_D3D9_CUBE_TEXTURE, D3DFMT_A8R8G8B8, 64, 64, 1,
                 STW_DXINTEROP_D3DUSAGE_RENDERTARGET, false);
   CHECK(!stw_dxinterop_copy_plan_make(&desc, true, &plan),
         "a D3D9Ex cube copy must be refused");
   CHECK(plan.reason == STW_DXINTEROP_REASON_COPY_COMBINATION,
         "reason=%s, expected COPY_COMBINATION",
         stw_dxinterop_reason_name(plan.reason));
}

/* 复制方向：三种 access 与锁定、解锁两个方向共六种组合逐一判。 */
static void
test_copy_direction(void)
{
   static const struct {
      enum stw_dxinterop_access access;
      enum stw_dxinterop_lock_op op;
      enum stw_dxinterop_copy_dir dir;
   } cases[] = {
      { STW_DXINTEROP_ACCESS_READ_ONLY, STW_DXINTEROP_LOCK,
        STW_DXINTEROP_COPY_DIR_TO_COPY },
      { STW_DXINTEROP_ACCESS_READ_ONLY, STW_DXINTEROP_UNLOCK,
        STW_DXINTEROP_COPY_DIR_NONE },
      { STW_DXINTEROP_ACCESS_READ_WRITE, STW_DXINTEROP_LOCK,
        STW_DXINTEROP_COPY_DIR_TO_COPY },
      { STW_DXINTEROP_ACCESS_READ_WRITE, STW_DXINTEROP_UNLOCK,
        STW_DXINTEROP_COPY_DIR_TO_ORIGINAL },
      { STW_DXINTEROP_ACCESS_WRITE_DISCARD, STW_DXINTEROP_LOCK,
        STW_DXINTEROP_COPY_DIR_NONE },
      { STW_DXINTEROP_ACCESS_WRITE_DISCARD, STW_DXINTEROP_UNLOCK,
        STW_DXINTEROP_COPY_DIR_TO_ORIGINAL },
   };

   for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      const enum stw_dxinterop_copy_dir dir =
         stw_dxinterop_copy_direction(cases[i].access, cases[i].op);

      CHECK(dir == cases[i].dir, "access=%s op=%s: dir=%s, expected %s",
            stw_dxinterop_access_name(cases[i].access),
            cases[i].op == STW_DXINTEROP_LOCK ? "lock" : "unlock",
            stw_dxinterop_copy_dir_name(dir),
            stw_dxinterop_copy_dir_name(cases[i].dir));
   }

   CHECK(strcmp(stw_dxinterop_copy_dir_name(STW_DXINTEROP_COPY_DIR_NONE),
                "none") == 0,
         "dir NONE name");
   CHECK(strcmp(stw_dxinterop_copy_dir_name(STW_DXINTEROP_COPY_DIR_TO_COPY),
                "original to copy") == 0,
         "dir TO_COPY name");
   CHECK(strcmp(stw_dxinterop_copy_dir_name(
                   STW_DXINTEROP_COPY_DIR_TO_ORIGINAL),
                "copy to original") == 0,
         "dir TO_ORIGINAL name");
}

/* 暂存描述：D3D11 与 D3D10 的两份暂存资源的描述逐字段核对，D3D9 锁不住的资源
 * 在计划里拒绝。输入取自：
 *   - 65536 字节的 ID3D11Buffer、64×64×8 R8G8B8A8_UNORM 的三维纹理、
 *     256 点 9 级的一维纹理。
 *   - 开发板实测的缓冲：platform.md 记 d3d11probe 的 sharex_buffer 用
 *     ByteWidth=256、Usage=DEFAULT、BindFlags=0、MiscFlags=SHARED 建缓冲，
 *     开发板实测 create=0x00000000 handle=0x00000000（ARM64 与 x64）。
 *   - 尚无实测的枚举输入一遍"未定"取值：DXGI_FORMAT_UNKNOWN、
 *     D3DFMT_UNKNOWN、D3D11_RESOURCE_DIMENSION_UNKNOWN（kind 取 UNKNOWN）。
 *   - D3D9Ex 在开发板会话 0 不可用（0x8876086A），D3D9 的暂存输入按 SDK 构造：
 *     D3DPOOL_DEFAULT 加 D3DUSAGE_DYNAMIC 的缓冲可锁，不带 DYNAMIC 的锁不住；
 *     开发板判据在交互式控制台会话复核。 */
static void
test_staging_plan(void)
{
   struct stw_dxinterop_desc desc;
   struct stw_dxinterop_staging_plan plan;

   /* 65536 字节的 D3D11 缓冲：读、写两份暂存缓冲的描述逐字段。 */
   desc = desc_11_texture2d(DXGI_FORMAT_UNKNOWN, 65536, 1, 1, 1, 1,
                           0x1u /* D3D11_BIND_VERTEX_BUFFER */, 0,
                           STW_DXINTEROP_USAGE_DEFAULT);
   desc.kind = STW_DXINTEROP_DX_D3D11_BUFFER;
   CHECK(stw_dxinterop_staging_plan_make(&desc, &plan),
         "a 65536-byte D3D11 buffer must have a staging plan");
   CHECK(plan.kind == STW_DXINTEROP_STAGING_BUFFER, "kind=%d, expected BUFFER",
         (int)plan.kind);
   CHECK(plan.format == STW_DXINTEROP_FORMAT_NONE,
         "a buffer has no pipe_format");
   CHECK(plan.dx_format == DXGI_FORMAT_UNKNOWN,
         "dx_format=%u, expected DXGI_FORMAT_UNKNOWN", plan.dx_format);
   CHECK(plan.width == 65536, "width=%u, expected 65536 bytes", plan.width);
   CHECK(plan.subresources == 1, "subresources=%u, expected 1",
         plan.subresources);
   CHECK(!plan.lock9, "a D3D11 buffer must not use Lock");
   CHECK(plan.read.kind == STW_DXINTEROP_STAGING_BUFFER &&
            plan.write.kind == STW_DXINTEROP_STAGING_BUFFER,
         "both staging buffers must have the buffer kind");
   CHECK(plan.read.width == 65536 && plan.write.width == 65536,
         "staging buffer widths=%u/%u, expected 65536", plan.read.width,
         plan.write.width);
   CHECK(plan.read.height == 1 && plan.read.depth == 1 &&
            plan.read.array_size == 1 && plan.read.mip_levels == 1,
         "staging buffer shape=%ux%ux%u array=%u mip=%u, expected 1x1x1 1 1",
         plan.read.width, plan.read.height, plan.read.depth,
         plan.read.array_size, plan.read.mip_levels);
   CHECK(plan.read.usage == STW_DXINTEROP_USAGE_STAGING &&
            plan.write.usage == STW_DXINTEROP_USAGE_STAGING,
         "staging usage=%u/%u, expected D3D11_USAGE_STAGING",
         plan.read.usage, plan.write.usage);
   CHECK(plan.read.cpu_access_flags == STW_DXINTEROP_CPU_ACCESS_READ,
         "read CPU access=0x%X, expected D3D11_CPU_ACCESS_READ",
         plan.read.cpu_access_flags);
   CHECK(plan.write.cpu_access_flags == STW_DXINTEROP_CPU_ACCESS_WRITE,
         "write CPU access=0x%X, expected D3D11_CPU_ACCESS_WRITE",
         plan.write.cpu_access_flags);
   CHECK(plan.read.bind_flags == 0 && plan.read.misc_flags == 0 &&
            plan.write.bind_flags == 0 && plan.write.misc_flags == 0,
         "staging resources must have no bind or misc flags");

   /* 开发板实测的 256 字节共享缓冲：MiscFlags 是原资源的，暂存描述不带它。 */
   desc = desc_11_texture2d(DXGI_FORMAT_UNKNOWN, 256, 1, 1, 1, 1, 0,
                           STW_DXINTEROP_MISC_SHARED,
                           STW_DXINTEROP_USAGE_DEFAULT);
   desc.kind = STW_DXINTEROP_DX_D3D11_BUFFER;
   CHECK(stw_dxinterop_staging_plan_make(&desc, &plan),
         "the board-measured 256-byte D3D11 buffer must have a staging plan");
   CHECK(plan.width == 256, "width=%u, expected the board-measured 256",
         plan.width);
   CHECK((plan.read.misc_flags & STW_DXINTEROP_MISC_SHARED) == 0,
         "the staging buffer must not carry SHARED (misc=0x%X)",
         plan.read.misc_flags);

   /* 64×64×8 R8G8B8A8_UNORM 的三维纹理。 */
   desc = desc_11_texture2d(DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64, 1, 1, 1,
                           STW_DXINTEROP_BIND_SHADER_RESOURCE, 0,
                           STW_DXINTEROP_USAGE_DEFAULT);
   desc.kind = STW_DXINTEROP_DX_D3D11_TEXTURE3D;
   desc.depth = 8;
   CHECK(stw_dxinterop_staging_plan_make(&desc, &plan),
         "a 3D texture must have a staging plan");
   CHECK(plan.kind == STW_DXINTEROP_STAGING_TEXTURE3D,
         "kind=%d, expected TEXTURE3D", (int)plan.kind);
   CHECK(plan.format == STW_DXINTEROP_FORMAT_R8G8B8A8_UNORM,
         "format=%u, expected R8G8B8A8_UNORM", (unsigned)plan.format);
   CHECK(plan.dx_format == DXGI_FORMAT_R8G8B8A8_UNORM,
         "dx_format=%u, expected 28", plan.dx_format);
   CHECK(plan.width == 64 && plan.height == 64 && plan.depth == 8,
         "shape=%ux%ux%u, expected 64x64x8", plan.width, plan.height,
         plan.depth);
   CHECK(plan.array_size == 1 && plan.mip_levels == 1,
         "array=%u mip=%u, expected 1 and 1", plan.array_size, plan.mip_levels);
   CHECK(plan.subresources == 1, "subresources=%u, expected 1 (three-dimensional "
         "textures have one slice per level)", plan.subresources);
   CHECK(plan.read.kind == STW_DXINTEROP_STAGING_TEXTURE3D &&
            plan.read.height == 64 && plan.read.depth == 8,
         "read staging shape=%ux%ux%u, expected 64x64x8", plan.read.width,
         plan.read.height, plan.read.depth);
   CHECK(plan.write.cpu_access_flags == STW_DXINTEROP_CPU_ACCESS_WRITE,
         "write CPU access=0x%X", plan.write.cpu_access_flags);

   /* 256 点、9 级的一维纹理：每级一份，共 9 份。 */
   desc = desc_11_texture2d(DXGI_FORMAT_R8G8B8A8_UNORM, 256, 1, 1, 9, 1,
                           STW_DXINTEROP_BIND_SHADER_RESOURCE, 0,
                           STW_DXINTEROP_USAGE_DEFAULT);
   desc.kind = STW_DXINTEROP_DX_D3D11_TEXTURE1D;
   CHECK(stw_dxinterop_staging_plan_make(&desc, &plan),
         "a 1D texture with 9 mips must have a staging plan");
   CHECK(plan.kind == STW_DXINTEROP_STAGING_TEXTURE1D,
         "kind=%d, expected TEXTURE1D", (int)plan.kind);
   CHECK(plan.mip_levels == 9, "mip_levels=%u, expected 9", plan.mip_levels);
   CHECK(plan.subresources == 9, "subresources=%u, expected 9", plan.subresources);
   CHECK(plan.read.mip_levels == 9 && plan.write.mip_levels == 9,
         "staging mip_levels=%u/%u, expected 9", plan.read.mip_levels,
         plan.write.mip_levels);

   /* 一维纹理数组 4 层、3 级：级数乘层数。 */
   desc = desc_11_texture2d(DXGI_FORMAT_R8G8B8A8_UNORM, 64, 1, 4, 3, 1,
                           STW_DXINTEROP_BIND_SHADER_RESOURCE, 0,
                           STW_DXINTEROP_USAGE_DEFAULT);
   desc.kind = STW_DXINTEROP_DX_D3D11_TEXTURE1D;
   CHECK(stw_dxinterop_staging_plan_make(&desc, &plan),
         "a 1D texture array must have a staging plan");
   CHECK(plan.array_size == 4 && plan.mip_levels == 3,
         "array=%u mip=%u, expected 4 and 3", plan.array_size, plan.mip_levels);
   CHECK(plan.subresources == 12, "subresources=%u, expected 12 (4 layers x 3 "
         "levels)", plan.subresources);

   /* D3D10 的三维纹理：字段同名，暂存用法与 CPU 访问位的取值相同。 */
   desc = desc_10_texture2d(DXGI_FORMAT_R8G8B8A8_UNORM, 32, 32, 1, 2, 1,
                           STW_DXINTEROP_BIND_SHADER_RESOURCE, 0,
                           STW_DXINTEROP_USAGE_DEFAULT);
   desc.kind = STW_DXINTEROP_DX_D3D10_TEXTURE3D;
   desc.depth = 4;
   CHECK(stw_dxinterop_staging_plan_make(&desc, &plan),
         "a D3D10 3D texture must have a staging plan");
   CHECK(plan.kind == STW_DXINTEROP_STAGING_TEXTURE3D &&
            plan.mip_levels == 2 && plan.subresources == 2,
         "D3D10 3D plan kind=%d mip=%u subresources=%u, expected 2 mips",
         (int)plan.kind, plan.mip_levels, plan.subresources);
   CHECK(plan.read.usage == STW_DXINTEROP_USAGE_STAGING,
         "D3D10 staging usage=%u, expected 3", plan.read.usage);

   /* D3D9Ex 的顶点缓冲：D3DPOOL_DEFAULT 加 D3DUSAGE_DYNAMIC 才能锁，暂存路线
    * 直接锁原资源。 */
   desc = desc_9(STW_DXINTEROP_DX_D3D9_VERTEX_BUFFER, 0, 4096, 1, 1,
                 D3DUSAGE_DYNAMIC, false);
   desc.lockable = true;
   CHECK(stw_dxinterop_staging_plan_make(&desc, &plan),
         "a lockable D3D9 vertex buffer must have a staging plan");
   CHECK(plan.kind == STW_DXINTEROP_STAGING_BUFFER && plan.lock9,
         "kind=%d lock9=%d, expected BUFFER with Lock", (int)plan.kind,
         (int)plan.lock9);
   CHECK(plan.width == 4096, "width=%u, expected the 4096-byte buffer",
         plan.width);
   CHECK(plan.subresources == 1, "subresources=%u, expected 1",
         plan.subresources);

   /* D3D9Ex 的体积纹理：同样要有 DYNAMIC 才锁得住。 */
   desc = desc_9(STW_DXINTEROP_DX_D3D9_VOLUME_TEXTURE, D3DFMT_A8R8G8B8, 32, 32,
                 1, D3DUSAGE_DYNAMIC, false);
   desc.depth = 8;
   desc.lockable = true;
   CHECK(stw_dxinterop_staging_plan_make(&desc, &plan),
         "a lockable D3D9 volume texture must have a staging plan");
   CHECK(plan.kind == STW_DXINTEROP_STAGING_TEXTURE3D && plan.lock9,
         "kind=%d lock9=%d, expected TEXTURE3D with LockBox", (int)plan.kind,
         (int)plan.lock9);
   CHECK(plan.format == STW_DXINTEROP_FORMAT_B8G8R8A8_UNORM,
         "format=%u, expected B8G8R8A8_UNORM", (unsigned)plan.format);

   /* 锁不住的 D3D9 缓冲与体积纹理：注册阶段拒绝，原因是锁不住（入口按 Usage 与
    * Pool 写日志），错误码 ERROR_OPEN_FAILED。 */
   desc = desc_9(STW_DXINTEROP_DX_D3D9_VERTEX_BUFFER, 0, 4096, 1, 1, 0, false);
   CHECK(!stw_dxinterop_staging_plan_make(&desc, &plan),
         "a non-lockable D3D9 vertex buffer must be refused");
   CHECK(plan.reason == STW_DXINTEROP_REASON_STAGING_LOCKABLE,
         "reason=%s, expected STAGING_LOCKABLE",
         stw_dxinterop_reason_name(plan.reason));
   CHECK(plan.error == ERROR_OPEN_FAILED, "error=%lu, expected ERROR_OPEN_FAILED",
         (unsigned long)plan.error);

   desc = desc_9(STW_DXINTEROP_DX_D3D9_VOLUME_TEXTURE, D3DFMT_A8R8G8B8, 32, 32,
                 1, 0, false);
   desc.depth = 8;
   CHECK(!stw_dxinterop_staging_plan_make(&desc, &plan),
         "a non-lockable D3D9 volume texture must be refused");
   CHECK(plan.reason == STW_DXINTEROP_REASON_STAGING_LOCKABLE,
         "reason=%s, expected STAGING_LOCKABLE",
         stw_dxinterop_reason_name(plan.reason));
   CHECK(plan.error == ERROR_OPEN_FAILED, "error=%lu, expected ERROR_OPEN_FAILED",
         (unsigned long)plan.error);

   /* 未定的格式与维度：DXGI_FORMAT_UNKNOWN 的一维纹理、D3DFMT_UNKNOWN 的体积
    * 纹理没有 pipe_format；D3D11_RESOURCE_DIMENSION_UNKNOWN 不是暂存路线的资源。 */
   desc = desc_11_texture2d(DXGI_FORMAT_UNKNOWN, 256, 1, 1, 1, 1,
                           STW_DXINTEROP_BIND_SHADER_RESOURCE, 0,
                           STW_DXINTEROP_USAGE_DEFAULT);
   desc.kind = STW_DXINTEROP_DX_D3D11_TEXTURE1D;
   CHECK(!stw_dxinterop_staging_plan_make(&desc, &plan),
         "a 1D texture with DXGI_FORMAT_UNKNOWN must be refused");
   CHECK(plan.reason == STW_DXINTEROP_REASON_FORMAT,
         "reason=%s, expected FORMAT", stw_dxinterop_reason_name(plan.reason));

   desc = desc_9(STW_DXINTEROP_DX_D3D9_VOLUME_TEXTURE, D3DFMT_UNKNOWN, 32, 32,
                 1, D3DUSAGE_DYNAMIC, false);
   desc.depth = 8;
   desc.lockable = true;
   CHECK(!stw_dxinterop_staging_plan_make(&desc, &plan),
         "a volume texture with D3DFMT_UNKNOWN must be refused");
   CHECK(plan.reason == STW_DXINTEROP_REASON_FORMAT,
         "reason=%s, expected FORMAT", stw_dxinterop_reason_name(plan.reason));

   desc = desc_11_texture2d(DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64, 1, 1, 1,
                           STW_DXINTEROP_BIND_SHADER_RESOURCE, 0,
                           STW_DXINTEROP_USAGE_DEFAULT);
   desc.api = STW_DXINTEROP_API_NONE;
   desc.kind = STW_DXINTEROP_DX_UNKNOWN;
   CHECK(!stw_dxinterop_staging_plan_make(&desc, &plan),
         "D3D11_RESOURCE_DIMENSION_UNKNOWN must be refused");
   CHECK(plan.reason == STW_DXINTEROP_REASON_KIND,
         "reason=%s, expected KIND", stw_dxinterop_reason_name(plan.reason));

   /* 二维纹理不在暂存路线上。 */
   desc = desc_11_texture2d(DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64, 1, 1, 1,
                           STW_DXINTEROP_BIND_SHADER_RESOURCE, 0,
                           STW_DXINTEROP_USAGE_DEFAULT);
   CHECK(!stw_dxinterop_staging_plan_make(&desc, &plan),
         "a 2D texture must not get a staging plan");
   CHECK(plan.reason == STW_DXINTEROP_REASON_ROUTE,
         "reason=%s, expected ROUTE", stw_dxinterop_reason_name(plan.reason));
}

/* 路线、句柄与原因的名字，以及原因到错误码的对应：日志与 GetLastError 都用
 * 这两张表。 */
static void
test_route_names(void)
{
   static const struct {
      enum stw_dxinterop_route route;
      const char *name;
   } routes[] = {
      { STW_DXINTEROP_ROUTE_NONE, "none" },
      { STW_DXINTEROP_ROUTE_ZERO_COPY, "zero-copy" },
      { STW_DXINTEROP_ROUTE_COPY, "copy" },
      { STW_DXINTEROP_ROUTE_STAGING, "staging" },
   };
   static const struct {
      enum stw_dxinterop_handle handle;
      const char *name;
   } handles[] = {
      { STW_DXINTEROP_HANDLE_NONE, "none" },
      { STW_DXINTEROP_HANDLE_NT, "nt" },
      { STW_DXINTEROP_HANDLE_KMT, "kmt" },
   };
   static const struct {
      enum stw_dxinterop_reason reason;
      DWORD error;
   } errors[] = {
      { STW_DXINTEROP_REASON_NONE, ERROR_SUCCESS },
      { STW_DXINTEROP_REASON_ACCESS, ERROR_INVALID_DATA },
      { STW_DXINTEROP_REASON_KIND, ERROR_OPEN_FAILED },
      { STW_DXINTEROP_REASON_GL_TYPE, ERROR_INVALID_DATA },
      { STW_DXINTEROP_REASON_API, ERROR_INVALID_DATA },
      { STW_DXINTEROP_REASON_FORMAT, ERROR_OPEN_FAILED },
      { STW_DXINTEROP_REASON_SHAPE, ERROR_INVALID_DATA },
      { STW_DXINTEROP_REASON_SAMPLES, ERROR_OPEN_FAILED },
      { STW_DXINTEROP_REASON_USAGE, ERROR_OPEN_FAILED },
      { STW_DXINTEROP_REASON_POOL, ERROR_OPEN_FAILED },
      { STW_DXINTEROP_REASON_LOCKABLE, ERROR_OPEN_FAILED },
      { STW_DXINTEROP_REASON_BUSY, ERROR_BUSY },
      { STW_DXINTEROP_REASON_ROUTE, ERROR_OPEN_FAILED },
      { STW_DXINTEROP_REASON_DEPTH, ERROR_OPEN_FAILED },
      { STW_DXINTEROP_REASON_COPY_COMBINATION, ERROR_OPEN_FAILED },
      { STW_DXINTEROP_REASON_CAPS_FAILED, ERROR_OPEN_FAILED },
      { STW_DXINTEROP_REASON_COPY_CREATE, ERROR_OPEN_FAILED },
      { STW_DXINTEROP_REASON_COPY_D3D, ERROR_LOCK_FAILED },
      { STW_DXINTEROP_REASON_STAGING_LOCKABLE, ERROR_OPEN_FAILED },
      { STW_DXINTEROP_REASON_STAGING_CREATE, ERROR_OPEN_FAILED },
      { STW_DXINTEROP_REASON_STAGING_D3D, ERROR_LOCK_FAILED },
      { STW_DXINTEROP_REASON_STAGING_GL, ERROR_LOCK_FAILED },
      { STW_DXINTEROP_REASON_D3D, ERROR_OPEN_FAILED },
      { STW_DXINTEROP_REASON_IMPORT, ERROR_OPEN_FAILED },
      { STW_DXINTEROP_REASON_GL_NAME, ERROR_INVALID_DATA },
      { STW_DXINTEROP_REASON_NOT_LOCKED, ERROR_NOT_LOCKED },
      { STW_DXINTEROP_REASON_SYNC_PATH, ERROR_LOCK_FAILED },
      { STW_DXINTEROP_REASON_SYNC_POINT, ERROR_LOCK_FAILED },
      { STW_DXINTEROP_REASON_SYNC_TIMEOUT, ERROR_LOCK_FAILED },
      { STW_DXINTEROP_REASON_SYNC_D3D, ERROR_LOCK_FAILED },
      { STW_DXINTEROP_REASON_SYNC_GL, ERROR_LOCK_FAILED },
   };

   for (unsigned i = 0; i < sizeof(routes) / sizeof(routes[0]); i++) {
      CHECK(strcmp(stw_dxinterop_route_name(routes[i].route), routes[i].name) ==
               0,
            "route %d: name=%s, expected %s", (int)routes[i].route,
            stw_dxinterop_route_name(routes[i].route), routes[i].name);
   }

   for (unsigned i = 0; i < sizeof(handles) / sizeof(handles[0]); i++) {
      CHECK(strcmp(stw_dxinterop_handle_name(handles[i].handle),
                   handles[i].name) == 0,
            "handle %d: name=%s, expected %s", (int)handles[i].handle,
            stw_dxinterop_handle_name(handles[i].handle), handles[i].name);
   }

   /* 每个原因都有名字，且名字不是 "unknown"；错误码按表。 */
   for (unsigned i = 0; i < STW_DXINTEROP_REASON_COUNT; i++) {
      CHECK(strcmp(stw_dxinterop_reason_name((enum stw_dxinterop_reason)i),
                   "unknown") != 0,
            "reason %u has no name", i);
   }

   for (unsigned i = 0; i < sizeof(errors) / sizeof(errors[0]); i++) {
      CHECK(stw_dxinterop_reason_error(errors[i].reason) == errors[i].error,
            "reason %s: error=%lu, expected %lu",
            stw_dxinterop_reason_name(errors[i].reason),
            (unsigned long)stw_dxinterop_reason_error(errors[i].reason),
            (unsigned long)errors[i].error);
   }

   /* 三条路线都接上了。 */
   CHECK(stw_dxinterop_route_ready(STW_DXINTEROP_ROUTE_ZERO_COPY),
         "the zero-copy path must be ready");
   CHECK(stw_dxinterop_route_ready(STW_DXINTEROP_ROUTE_COPY),
         "the copy path must be ready");
   CHECK(stw_dxinterop_route_ready(STW_DXINTEROP_ROUTE_STAGING),
         "the staging path must be ready");
}

/* 同步路线的选路。输入取开发板实测的两个 HRESULT 与 zink 屏的导入能力：
 * 的 `fence_shared_hr=0x00000000`、`fence_handle_hr=0x00000000`
 * （CreateFence(D3D11_FENCE_FLAG_SHARED) 与 CreateSharedHandle 都成功），
 * 开机日志里 zink 报 "D3D fence import as timeline semaphore is on: importable"。
 * 同一行的 `mt_protected=0` 只影响 Enter/Leave 是否真的互斥，不影响选路。 */
static void
test_sync_path(void)
{
   const bool fence_created = 0x00000000u == 0;  /* 开发板实测 fence_shared_hr */
   const bool handle_created = 0x00000000u == 0; /* 开发板实测 fence_handle_hr */
   const bool fence_available = fence_created && handle_created;

   CHECK(stw_dxinterop_sync_path_pick(fence_available, true) ==
            STW_DXINTEROP_SYNC_PATH_SHARED_FENCE,
         "both sides available: path=%s, expected the shared fence",
         stw_dxinterop_sync_path_name(
            stw_dxinterop_sync_path_pick(fence_available, true)));
   CHECK(stw_dxinterop_sync_path_pick(fence_available, false) ==
            STW_DXINTEROP_SYNC_PATH_EVENT_QUERY,
         "the GL cannot import the fence: the event query must be used");
   CHECK(stw_dxinterop_sync_path_pick(false, true) ==
            STW_DXINTEROP_SYNC_PATH_EVENT_QUERY,
         "the device cannot create the fence: the event query must be used");
   CHECK(stw_dxinterop_sync_path_pick(false, false) ==
            STW_DXINTEROP_SYNC_PATH_EVENT_QUERY,
         "neither side available: the event query must be used");

   CHECK(strcmp(stw_dxinterop_sync_path_name(STW_DXINTEROP_SYNC_PATH_NONE),
                "none") == 0,
         "path NONE name");
   CHECK(strcmp(stw_dxinterop_sync_path_name(
                   STW_DXINTEROP_SYNC_PATH_SHARED_FENCE),
                "shared fence") == 0,
         "path SHARED_FENCE name");
   CHECK(strcmp(stw_dxinterop_sync_path_name(
                   STW_DXINTEROP_SYNC_PATH_EVENT_QUERY),
                "event query") == 0,
         "path EVENT_QUERY name");
}

/* 共享栅栏的点值：从 0 起，锁定一次、解锁一次后为 2；到 UINT64_MAX - 1 为止，
 * 之后再取点被拒绝且不回绕。 */
static void
test_point_next(void)
{
   uint64_t point = 0;
   uint64_t next = 0;

   CHECK(stw_dxinterop_point_next(0, &next), "the first point must be taken");
   CHECK(next == 1, "first point=%llu, expected 1", (unsigned long long)next);
   point = next;

   /* 一次锁定、一次解锁 */
   CHECK(stw_dxinterop_point_next(point, &next), "the second point must be taken");
   CHECK(next == 2, "point after one lock and one unlock=%llu, expected 2",
         (unsigned long long)next);
   point = next;

   CHECK(stw_dxinterop_point_next(UINT64_MAX - 2, &next),
         "the last usable point must be taken");
   CHECK(next == UINT64_MAX - 1, "last point=%llu, expected UINT64_MAX - 1",
         (unsigned long long)next);

   next = 0x1234u;
   CHECK(!stw_dxinterop_point_next(UINT64_MAX - 1, &next),
         "a point after UINT64_MAX - 1 must be refused");
   CHECK(next == 0x1234u,
         "a refused point must not be written (next=0x%llx)",
         (unsigned long long)next);

   next = 0x1234u;
   CHECK(!stw_dxinterop_point_next(UINT64_MAX, &next),
         "a point after UINT64_MAX must be refused");
   CHECK(next == 0x1234u, "a refused point must not be written");

   CHECK(point == 2, "the counter must not wrap");
}

/* 锁状态转换：一组 3 个对象。第 2 个已锁定时整组 ERROR_BUSY 且三个状态不变；
 * 第 3 个属于另一设备时 ERROR_INVALID_DATA；全部未锁定的一整组一次全变为锁定，
 * 解锁对称。 */
static void
test_lock_group(void)
{
   struct stw_dxinterop_lock_item items[3];
   struct stw_dxinterop_lock_result result;

   /* 全部未锁定：一次全变为锁定。 */
   for (unsigned i = 0; i < 3; i++) {
      items[i].valid = true;
      items[i].same_device = true;
      items[i].locked = false;
   }

   CHECK(stw_dxinterop_lock_group(STW_DXINTEROP_LOCK, items, 3, &result),
         "a group of unlocked objects must be locked");
   CHECK(result.status == STW_DXINTEROP_LOCK_OK, "status=%d", (int)result.status);
   CHECK(result.error == ERROR_SUCCESS, "error=%lu", (unsigned long)result.error);
   for (unsigned i = 0; i < 3; i++)
      CHECK(items[i].locked, "item %u must be locked after the call", i);

   /* 解锁对称。 */
   CHECK(stw_dxinterop_lock_group(STW_DXINTEROP_UNLOCK, items, 3, &result),
         "a group of locked objects must be unlocked");
   for (unsigned i = 0; i < 3; i++)
      CHECK(!items[i].locked, "item %u must be unlocked after the call", i);

   /* 第 2 个已锁定：整组 ERROR_BUSY，三个状态都不变。 */
   items[0].locked = false;
   items[1].locked = true;
   items[2].locked = false;

   CHECK(!stw_dxinterop_lock_group(STW_DXINTEROP_LOCK, items, 3, &result),
         "a group with a locked object must be refused");
   CHECK(result.status == STW_DXINTEROP_LOCK_BUSY, "status=%d, expected BUSY",
         (int)result.status);
   CHECK(result.error == ERROR_BUSY, "error=%lu, expected ERROR_BUSY",
         (unsigned long)result.error);
   CHECK(result.index == 1, "index=%u, expected 1", result.index);
   CHECK(!items[0].locked && items[1].locked && !items[2].locked,
         "no item may change when the group is refused");

   /* 第 3 个属于另一设备：整组 ERROR_INVALID_DATA，状态不变。 */
   for (unsigned i = 0; i < 3; i++)
      items[i].locked = false;
   items[2].same_device = false;

   CHECK(!stw_dxinterop_lock_group(STW_DXINTEROP_LOCK, items, 3, &result),
         "a group with an object of another device must be refused");
   CHECK(result.status == STW_DXINTEROP_LOCK_OTHER_DEVICE,
         "status=%d, expected OTHER_DEVICE", (int)result.status);
   CHECK(result.error == ERROR_INVALID_DATA, "error=%lu, expected ERROR_INVALID_DATA",
         (unsigned long)result.error);
   CHECK(result.index == 2, "index=%u, expected 2", result.index);
   CHECK(!items[0].locked && !items[1].locked && !items[2].locked,
         "no item may change when the group is refused");

   items[2].same_device = true;

   /* 句柄不是已注册的互操作对象。 */
   items[0].valid = false;
   CHECK(!stw_dxinterop_lock_group(STW_DXINTEROP_LOCK, items, 3, &result),
         "a group with an invalid handle must be refused");
   CHECK(result.status == STW_DXINTEROP_LOCK_INVALID_HANDLE,
         "status=%d, expected INVALID_HANDLE", (int)result.status);
   CHECK(result.error == ERROR_INVALID_DATA, "error=%lu, expected ERROR_INVALID_DATA",
         (unsigned long)result.error);
   CHECK(result.index == 0, "index=%u, expected 0", result.index);
   items[0].valid = true;

   /* 解锁时第 2 个未锁定：ERROR_NOT_LOCKED，整组不变。 */
   items[0].locked = true;
   items[1].locked = false;
   items[2].locked = true;

   CHECK(!stw_dxinterop_lock_group(STW_DXINTEROP_UNLOCK, items, 3, &result),
         "a group with an unlocked object must be refused");
   CHECK(result.status == STW_DXINTEROP_LOCK_NOT_LOCKED,
         "status=%d, expected NOT_LOCKED", (int)result.status);
   CHECK(result.error == ERROR_NOT_LOCKED, "error=%lu, expected ERROR_NOT_LOCKED",
         (unsigned long)result.error);
   CHECK(result.index == 1, "index=%u, expected 1", result.index);
   CHECK(items[0].locked && !items[1].locked && items[2].locked,
         "no item may change when the group is refused");

   /* 空组：成功地不改任何东西。 */
   CHECK(stw_dxinterop_lock_group(STW_DXINTEROP_LOCK, items, 0, &result),
         "an empty group must succeed");
   CHECK(result.status == STW_DXINTEROP_LOCK_OK, "status=%d", (int)result.status);

   /* 状态到错误码的对应。 */
   CHECK(stw_dxinterop_lock_status_error(STW_DXINTEROP_LOCK_OK) == ERROR_SUCCESS, "OK");
   CHECK(stw_dxinterop_lock_status_error(STW_DXINTEROP_LOCK_BUSY) == ERROR_BUSY,
         "BUSY");
   CHECK(stw_dxinterop_lock_status_error(STW_DXINTEROP_LOCK_NOT_LOCKED) ==
            ERROR_NOT_LOCKED,
         "NOT_LOCKED");
   CHECK(stw_dxinterop_lock_status_error(STW_DXINTEROP_LOCK_INVALID_HANDLE) ==
            ERROR_INVALID_DATA,
         "INVALID_HANDLE");
   CHECK(stw_dxinterop_lock_status_error(STW_DXINTEROP_LOCK_OTHER_DEVICE) ==
            ERROR_INVALID_DATA,
         "OTHER_DEVICE");
}

/* 设备版本的判定。输入取实测的回答：
 *   - 电脑上实测（D3D11CreateDevice、D3D10CreateDevice、D3D10CreateDevice1，硬件
 *     与 WARP）：D3D11 设备对 ID3D10Device 回 0x80004002，对 ID3D11Device 回 0；
 *     D3D10 与 D3D10.1 设备对两者都回 0。
 *   - 开发板实测：D3D10CreateDevice1 建的设备被认成 api=D3D11，锁定时
 *     ID3D11DeviceContext4::Signal 回 0x887a0001。即 D3D10 设备回答了
 *     ID3D11Device，这一项必须判成 D3D10。 */
static void
test_api_pick(void)
{
   /* D3D10 设备：两个接口都回答。 */
   CHECK(stw_dxinterop_api_pick(true, true, false) == STW_DXINTEROP_API_D3D10,
         "d3d10 device answering both");
   /* D3D11 设备：只回答 ID3D11Device。 */
   CHECK(stw_dxinterop_api_pick(false, true, false) == STW_DXINTEROP_API_D3D11,
         "d3d11 device");
   CHECK(stw_dxinterop_api_pick(true, false, false) == STW_DXINTEROP_API_D3D10,
         "d3d10 only");
   CHECK(stw_dxinterop_api_pick(false, false, true) == STW_DXINTEROP_API_D3D9EX,
         "d3d9ex");
   CHECK(stw_dxinterop_api_pick(false, false, false) == STW_DXINTEROP_API_NONE,
         "none");
   /* D3D9Ex 设备不会同时回答 D3D10/11；表外组合按次序取第一项。 */
   CHECK(stw_dxinterop_api_pick(false, true, true) == STW_DXINTEROP_API_D3D11,
         "d3d11 before d3d9ex");
   CHECK(stw_dxinterop_api_pick(true, true, true) == STW_DXINTEROP_API_D3D10,
         "all three");
}

/* GL 名字的三种状态与处置。输入取开发板实测：探针 glGenRenderbuffers 得到名字 1，
 * 名字表里是占位对象（Name 为 0），旧实现把资源写进占位对象后
 * glFramebufferRenderbuffer 报 "non-existent renderbuffer 1"；glGenBuffers 得到
 * 的名字在核心档上下文里经 _mesa_handle_bind_buffer_gen（未先查表）报
 * "non-gen name"。 */
static void
test_name_rules(void)
{
   /* 状态 */
   CHECK(stw_dxinterop_name_state_of(false, 0, 1) == STW_DXINTEROP_NAME_MISSING,
         "missing");
   CHECK(stw_dxinterop_name_state_of(true, 0, 1) ==
            STW_DXINTEROP_NAME_PLACEHOLDER,
         "board: glGenRenderbuffers name 1, placeholder Name 0");
   CHECK(stw_dxinterop_name_state_of(true, 1, 1) == STW_DXINTEROP_NAME_OBJECT,
         "object name 1");
   CHECK(stw_dxinterop_name_state_of(true, 7, 7) == STW_DXINTEROP_NAME_OBJECT,
         "object name 7");
   /* 条目的 Name 与键不同：只有占位对象如此。 */
   CHECK(stw_dxinterop_name_state_of(true, 3, 7) ==
            STW_DXINTEROP_NAME_PLACEHOLDER,
         "name differs from key");
   CHECK(stw_dxinterop_name_state_of(false, 7, 7) == STW_DXINTEROP_NAME_MISSING,
         "not found ignores object_name");

   /* 注册时的处置：两个档各三种状态。 */
   CHECK(stw_dxinterop_name_bind_action(STW_DXINTEROP_NAME_PLACEHOLDER, true) ==
            STW_DXINTEROP_NAME_CREATE,
         "core placeholder creates");
   CHECK(stw_dxinterop_name_bind_action(STW_DXINTEROP_NAME_PLACEHOLDER, false) ==
            STW_DXINTEROP_NAME_CREATE,
         "compat placeholder creates");
   CHECK(stw_dxinterop_name_bind_action(STW_DXINTEROP_NAME_MISSING, true) ==
            STW_DXINTEROP_NAME_REFUSE,
         "core missing refuses");
   CHECK(stw_dxinterop_name_bind_action(STW_DXINTEROP_NAME_MISSING, false) ==
            STW_DXINTEROP_NAME_CREATE,
         "compat missing creates");
   CHECK(stw_dxinterop_name_bind_action(STW_DXINTEROP_NAME_OBJECT, true) ==
            STW_DXINTEROP_NAME_USE,
         "core object used");
   CHECK(stw_dxinterop_name_bind_action(STW_DXINTEROP_NAME_OBJECT, false) ==
            STW_DXINTEROP_NAME_USE,
         "compat object used");

   /* 注销时的处置：只有真对象且存储仍是本次注册的才解除。 */
   CHECK(stw_dxinterop_name_unbind(STW_DXINTEROP_NAME_OBJECT, true),
         "own object unbinds");
   CHECK(!stw_dxinterop_name_unbind(STW_DXINTEROP_NAME_OBJECT, false),
         "reused name with other storage is left alone");
   CHECK(!stw_dxinterop_name_unbind(STW_DXINTEROP_NAME_PLACEHOLDER, true),
         "placeholder is left alone");
   CHECK(!stw_dxinterop_name_unbind(STW_DXINTEROP_NAME_PLACEHOLDER, false),
         "placeholder is left alone (no storage)");
   CHECK(!stw_dxinterop_name_unbind(STW_DXINTEROP_NAME_MISSING, false),
         "deleted name is left alone");

   /* 名字：每个取值一个非空且不为 unknown 的名字，表外取值为 unknown。 */
   for (unsigned s = STW_DXINTEROP_NAME_MISSING; s <= STW_DXINTEROP_NAME_OBJECT;
        s++)
      CHECK(strcmp(stw_dxinterop_name_state_name(
                      (enum stw_dxinterop_name_state)s),
                   "unknown") != 0,
            "state name %u", s);
   CHECK(strcmp(stw_dxinterop_name_state_name((enum stw_dxinterop_name_state)99),
                "unknown") == 0,
         "state name out of range");
   for (unsigned f = STW_DXINTEROP_NAME_FAULT_NONE;
        f <= STW_DXINTEROP_NAME_FAULT_NO_MEMORY; f++)
      CHECK(strcmp(stw_dxinterop_name_fault_name(
                      (enum stw_dxinterop_name_fault)f),
                   "unknown") != 0,
            "fault name %u", f);
   CHECK(strcmp(stw_dxinterop_name_fault_name((enum stw_dxinterop_name_fault)99),
                "unknown") == 0,
         "fault name out of range");
}

/* 导入绑定的换算。D3D9 的输入取电脑上 -dxi9 实测的资源：CreateRenderTarget 的
 * 表面与 CreateTexture(D3DUSAGE_RENDERTARGET) 的纹理都是 Usage=0x1；
 * D3DUSAGE_DYNAMIC（0x200）的顶点缓冲。D3D11 取电脑上实测的交换链后备缓冲
 * bind=0x20。旧实现对 D3D9 一律给 0，导入的纹理不带渲染目标位，挂到帧缓冲对
 * 象时 st_atom_framebuffer.c 的断言失败、进程中止。 */
static void
test_import_bind(void)
{
   struct stw_dxinterop_desc d;

   memset(&d, 0, sizeof(d));
   d.api = STW_DXINTEROP_API_D3D9EX;
   d.kind = STW_DXINTEROP_DX_D3D9_TEXTURE;
   d.usage = STW_DXINTEROP_D3DUSAGE_RENDERTARGET;
   CHECK(stw_dxinterop_import_bind_flags(&d) ==
            (STW_DXINTEROP_BIND_RENDER_TARGET | STW_DXINTEROP_BIND_SHADER_RESOURCE),
         "d3d9 render target texture");

   /* 渲染目标表面在 D3D9 里只有渲染目标位；注册成 GL_TEXTURE_2D 或
    * GL_TEXTURE_RECTANGLE 时按 GL 目标补采样位，注册成渲染缓冲时不补。 */
   d.kind = STW_DXINTEROP_DX_D3D9_SURFACE;
   CHECK(stw_dxinterop_import_bind_flags(&d) == STW_DXINTEROP_BIND_RENDER_TARGET,
         "d3d9 render target surface");
   CHECK(stw_dxinterop_gl_bind_flags(stw_dxinterop_import_bind_flags(&d),
                                     GL_TEXTURE_2D) ==
            (STW_DXINTEROP_BIND_RENDER_TARGET | STW_DXINTEROP_BIND_SHADER_RESOURCE),
         "d3d9 render target surface as GL_TEXTURE_2D");
   CHECK(stw_dxinterop_gl_bind_flags(stw_dxinterop_import_bind_flags(&d),
                                     GL_TEXTURE_RECTANGLE) ==
            (STW_DXINTEROP_BIND_RENDER_TARGET | STW_DXINTEROP_BIND_SHADER_RESOURCE),
         "d3d9 render target surface as GL_TEXTURE_RECTANGLE");
   CHECK(stw_dxinterop_gl_bind_flags(stw_dxinterop_import_bind_flags(&d),
                                     GL_RENDERBUFFER) ==
            STW_DXINTEROP_BIND_RENDER_TARGET,
         "d3d9 render target surface as GL_RENDERBUFFER");

   d.usage = STW_DXINTEROP_D3DUSAGE_DEPTHSTENCIL;
   CHECK(stw_dxinterop_import_bind_flags(&d) == STW_DXINTEROP_BIND_DEPTH_STENCIL,
         "d3d9 depth stencil surface");

   d.kind = STW_DXINTEROP_DX_D3D9_CUBE_TEXTURE;
   d.usage = 0;
   CHECK(stw_dxinterop_import_bind_flags(&d) == STW_DXINTEROP_BIND_SHADER_RESOURCE,
         "d3d9 plain cube texture");

   d.kind = STW_DXINTEROP_DX_D3D9_VOLUME_TEXTURE;
   CHECK(stw_dxinterop_import_bind_flags(&d) == STW_DXINTEROP_BIND_SHADER_RESOURCE,
         "d3d9 volume texture");

   d.kind = STW_DXINTEROP_DX_D3D9_VERTEX_BUFFER;
   d.usage = 0x200u; /* D3DUSAGE_DYNAMIC */
   CHECK(stw_dxinterop_import_bind_flags(&d) == 0, "d3d9 dynamic vertex buffer");

   d.kind = STW_DXINTEROP_DX_D3D9_SURFACE;
   d.usage = 0;
   CHECK(stw_dxinterop_import_bind_flags(&d) == 0, "d3d9 plain surface");
   /* 缓冲不按 GL 目标补用途；什么用途都没有时补采样位。 */
   CHECK(stw_dxinterop_gl_bind_flags(0, GL_NONE) ==
            STW_DXINTEROP_BIND_SHADER_RESOURCE,
         "buffer without bind flags");
   CHECK(stw_dxinterop_gl_bind_flags(STW_DXINTEROP_BIND_DEPTH_STENCIL,
                                     GL_RENDERBUFFER) ==
            (STW_DXINTEROP_BIND_DEPTH_STENCIL | STW_DXINTEROP_BIND_RENDER_TARGET),
         "depth stencil surface as GL_RENDERBUFFER");

   /* D3D11 与 D3D10：BindFlags 原样，Usage 不参与。 */
   memset(&d, 0, sizeof(d));
   d.api = STW_DXINTEROP_API_D3D11;
   d.kind = STW_DXINTEROP_DX_D3D11_TEXTURE2D;
   d.bind_flags = 0x20u;
   d.usage = STW_DXINTEROP_D3DUSAGE_RENDERTARGET;
   CHECK(stw_dxinterop_import_bind_flags(&d) == 0x20u, "d3d11 back buffer");
   d.api = STW_DXINTEROP_API_D3D10;
   d.kind = STW_DXINTEROP_DX_D3D10_TEXTURE2D;
   d.bind_flags = STW_DXINTEROP_BIND_SHADER_RESOURCE;
   CHECK(stw_dxinterop_import_bind_flags(&d) == STW_DXINTEROP_BIND_SHADER_RESOURCE,
         "d3d10 shader resource");
}

int
main(void)
{
   run_test("row_count", test_row_count);
   run_test("table_rows", test_table_rows);
   run_test("all_pairs", test_all_pairs);
   run_test("spec_example", test_spec_example);
   run_test("gl_type_names", test_gl_type_names);
   run_test("dx_kind_api", test_dx_kind_api);
   run_test("access", test_access);
   run_test("error_names", test_error_names);
   run_test("dxgi_formats", test_dxgi_formats);
   run_test("d3d9_formats", test_d3d9_formats);
   run_test("classify", test_classify);
   run_test("copy_plan", test_copy_plan);
   run_test("copy_direction", test_copy_direction);
   run_test("staging_plan", test_staging_plan);
   run_test("route_names", test_route_names);
   run_test("sync_path", test_sync_path);
   run_test("point_next", test_point_next);
   run_test("lock_group", test_lock_group);
   run_test("api_pick", test_api_pick);
   run_test("name_rules", test_name_rules);
   run_test("import_bind", test_import_bind);

   printf("stw_dxinterop_rules_test: %u checks, %d failure(s)\n", checks,
          failures);

   if (failures != 0) {
      printf("stw_dxinterop_rules_test: FAIL (%d checks failed)\n", failures);
      return 1;
   }

   printf("stw_dxinterop_rules_test: PASS (0 checks failed)\n");
   return 0;
}
