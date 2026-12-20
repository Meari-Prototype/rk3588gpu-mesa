/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D9NonLegacyMath_test.cpp --
 *    D3D9NonLegacyMath.h 的 PC 单测：按 d3d9.dll 实发的固定功能光照着色器
 *    逐条复算聚光灯与多光源，核对翻译器的 RCP、POW 钳位让输出颜色与 D3D9
 *    光照公式一致，不出 NaN。
 *
 *    输入（真实输入，按
 *      - 着色器：电脑上 x64 d3d9.dll  在接口档 0x4002 下交给
 *        用户态驱动的 vs_2_0（探针 -ff2 的聚光灯相与多光源相），在驱动入口
 *        pfnCreateVertexShaderFunc 截下后用 D3DDisassemble 反汇编，下面的
 *        Spot/Point/Directional 三段逐条对应反汇编（注释里是原指令）。
 *      - 光源与材质：探针 d3d9probe.c 的 ff2_init_light 与 -ff2 第 2、3 项
 *        （spot、multi）的设值；常量槽里的排列取自同一次截到的
 *        pfnSetVertexShaderConst（每盏灯 7 个寄存器：环境、漫反射、镜面、
 *        方向、位置、衰减与 Falloff、cos(Theta/2)/cos(Phi/2)/Range）。
 *      - 开发板实测：这两相在 WARP（Microsoft Basic Render Driver）上读回
 *        0x00000000，与下面按 IEEE 规则复算的结果相同。
 *
 *    分组：
 *      1. 钳位界与三个参考算式的取值（含无穷、NaN、0 的 0 次方）。
 *      2. 探针 spot 相（Theta == Phi、Falloff 1）：D3D9 公式 0x0000ff00；
 *         翻译器语义复算同值；IEEE 规则复算出 NaN，颜色 0x00000000。
 *      3. 探针 multi 相（方向红＋点绿＋聚光蓝）：公式与翻译器都是
 *         0x00ffffff；IEEE 规则 0x00000000。
 *      4. Falloff 2（Theta == Phi）：只夹 RCP 时 pow 溢出、出 NaN；RCP 与
 *         POW 都夹时在锥内是 0x0000ff00，在锥外是 0x00000000，与公式一致。
 * 文档：D9-DEV-FF
 */

#include "D3D9NonLegacyMath.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>

static int g_failures;

#define CHECK(cond) \
   do { \
      if (!(cond)) { \
         fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #cond); \
         ++g_failures; \
      } \
   } while (0)

struct Vec {
   float x, y, z;
};

static Vec
V(float x, float y, float z)
{
   Vec v = { x, y, z };
   return v;
}

static float
Dot(Vec a, Vec b)
{
   return a.x * b.x + a.y * b.y + a.z * b.z;
}

static Vec
Neg(Vec a)
{
   return V(-a.x, -a.y, -a.z);
}

/* 着色器的算术口径 */
enum MathMode {
   MATH_IEEE,          /* rcp/rsq/pow 不夹（开发板上 WARP 的结果与它相同） */
   MATH_CLAMP_RCP,     /* 只夹 RCP、RSQ（加 POW 钳位之前的翻译器） */
   MATH_NONLEGACY,     /* 夹 RCP、RSQ 与 POW（现在的翻译器） */
};

static float
Rcp(MathMode m, float x)
{
   return m == MATH_IEEE ? 1.0f / x : d3d9_nonlegacy_rcp(x);
}

/* RSQ 的翻译：rsq(|x|) 再夹上界 FLT_MAX（D3D9NineShader.c 的 RSQ）。 */
static float
Rsq(MathMode m, float x)
{
   const float r = 1.0f / sqrtf(fabsf(x));
   return m == MATH_IEEE ? r : fminf(FLT_MAX, r);
}

static float
Pow(MathMode m, float base, float exponent)
{
   if (m == MATH_NONLEGACY)
      return d3d9_nonlegacy_pow(base, exponent);
   return exponent == 0.0f ? 1.0f : powf(fabsf(base), exponent);
}

/* D3D9 的 MAX 翻成 SGE + CMP：a >= b 取 a，否则取 b。 */
static float
Max(float a, float b)
{
   return a >= b ? a : b;
}

static float
Slt(float a, float b)
{
   return a < b ? 1.0f : 0.0f;
}

static float
Sge(float a, float b)
{
   return a >= b ? 1.0f : 0.0f;
}

/* vs_1/2 的 oD0 带饱和：NaN 夹成 0（NIR fsat 的口径）。 */
static float
Sat(float x)
{
   if (x != x)
      return 0.0f;
   return x < 0.0f ? 0.0f : (x > 1.0f ? 1.0f : x);
}

/* 运行时交给驱动的一盏灯（常量槽 7 个寄存器里本测试用到的几项）。 */
struct Light {
   enum { DIRECTIONAL, POINT, SPOT } type;
   Vec diffuse;
   Vec direction;
   Vec position;
   float atten0, atten1, atten2, falloff;
   float cos_half_theta, cos_half_phi, range;
};

/* 探针 ff2_init_light：方向 (0,0,1)、位置原点、Attenuation0 1、Range 10、
 * Theta = Phi = 1.5707963、Falloff 1；颜色另给。cos 半角与运行时一样按
 * 单精度现算，两者逐位相同。 */
static Light
ProbeLight(int type, Vec diffuse, float falloff)
{
   Light l;
   l.type = (decltype(l.type))type;
   l.diffuse = diffuse;
   l.direction = V(0.0f, 0.0f, 1.0f);
   l.position = V(0.0f, 0.0f, 0.0f);
   l.atten0 = 1.0f;
   l.atten1 = 0.0f;
   l.atten2 = 0.0f;
   l.falloff = falloff;
   l.cos_half_theta = cosf(1.5707963f * 0.5f);
   l.cos_half_phi = cosf(1.5707963f * 0.5f);
   l.range = 10.0f;
   return l;
}

/* 一个顶点：探针点精灵的唯一顶点在 (0,0,0.5)，法线 (0,0,-1)，顶点色白
 * （漫反射材质源是顶点色）。世界、观察、投影都是单位阵。 */
struct Vertex {
   Vec pos;
   Vec normal;
   Vec color;
};

/* 运行时着色器的一段灯光（方向光、点光源、聚光灯三种），r10 累加漫反射。
 * 材质环境与灯的环境色在探针里都是 0，环境项只保留乘法（它乘的是衰减与
 * 聚光因子，NaN 会经它进 r10）。 */
static void
LightBlock(MathMode m, const Light &l, const Vertex &v, Vec *r10)
{
   const Vec material_ambient = V(0.0f, 0.0f, 0.0f);   /* c100 */
   const Vec light_ambient = V(0.0f, 0.0f, 0.0f);      /* c105[aL] */
   float atten = 1.0f;
   Vec L;

   if (l.type == Light::DIRECTIONAL) {
      L = Neg(l.direction);                          /* dp3 r9.x, r1, -c108[aL] */
   } else {
      Vec r5 = V(l.position.x - v.pos.x, l.position.y - v.pos.y,
                 l.position.z - v.pos.z);            /* add r5.xyz, c109, -r0 */
      float r9y = Dot(r5, r5);                       /* dp3 r9.y, r5, r5 */
      r9y = Rsq(m, r9y);                             /* rsq r9.y, r9.y */
      r5 = V(r5.x * r9y, r5.y * r9y, r5.z * r9y);    /* mul r5.xyz, r5, r9.y */
      r9y = Rcp(m, r9y);                             /* rcp r9.y, r9.y：距离 */
      float r9z = Sge(l.range, r9y);                 /* sge r9.z, c111.z, r9.y */
      float r9w = l.atten2 * r9y;                    /* mul r9.w, c110.z, r9.y */
      r9w = l.atten1 + r9w;                          /* add r9.w, c110.y, r9.w */
      r9w = r9w * r9y + l.atten0;                    /* mad r9.w, r9.w, r9.y, c110.x */
      r9w = Rcp(m, r9w);                             /* rcp r9.w, r9.w */
      r9z = r9z * r9w;                               /* mul r9.z, r9.z, r9.w */
      if (l.type == Light::SPOT) {
         const float rho = Dot(r5, Neg(l.direction)); /* dp3 r9.y, r5, -c108 */
         float r7w = l.cos_half_theta - l.cos_half_phi; /* add r7.w, c111.x, -c111.y */
         r7w = Rcp(m, r7w);                          /* rcp r7.w, r7.w */
         const float r7x = rho - l.cos_half_phi;     /* add r7.x, r9.y, -c111.y */
         r7w = r7w * r7x;                            /* mul r7.w, r7.w, r7.x */
         r7w = Pow(m, r7w, l.falloff);               /* pow r7.w, r7.w, c110.w */
         const float r7y = Slt(l.cos_half_theta, rho); /* slt r7.y, c111.x, r9.y */
         r7w = Max(r7w, r7y);                        /* max r7.w, r7.w, r7.y */
         const float r7z = Slt(l.cos_half_phi, rho); /* slt r7.z, c111.y, r9.y */
         r7w = r7w * r7z;                            /* mul r7.w, r7.w, r7.z */
         r9z = r9z * r7w;                            /* mul r9.z, r9.z, r7.w */
      }
      atten = r9z;
      L = r5;
   }

   const float ndotl = Dot(v.normal, L);             /* dp3 r9.x, r1, r5 */
   if (ndotl > 0.0f) {                               /* if_gt r9.x, c0.x */
      Vec r8 = V(ndotl * v.color.x, ndotl * v.color.y, ndotl * v.color.z);
      r8 = V(r8.x * l.diffuse.x, r8.y * l.diffuse.y, r8.z * l.diffuse.z);
      if (l.type == Light::DIRECTIONAL)              /* add r10.xyz, r8, r10 */
         *r10 = V(r10->x + r8.x, r10->y + r8.y, r10->z + r8.z);
      else                                           /* mad r10.xyz, r8, r9.z, r10 */
         *r10 = V(r8.x * atten + r10->x, r8.y * atten + r10->y,
                  r8.z * atten + r10->z);
   }
   const Vec r7 = V(material_ambient.x * atten, material_ambient.y * atten,
                    material_ambient.z * atten);    /* mul r7.xyz, c100, r9.z */
   *r10 = V(r7.x * light_ambient.x + r10->x, r7.y * light_ambient.y + r10->y,
            r7.z * light_ambient.z + r10->z);       /* mad r10.xyz, r7, c105, r10 */
}

static uint32_t
Pack(Vec c)
{
   const uint32_t r = (uint32_t)lrintf(Sat(c.x) * 255.0f);
   const uint32_t g = (uint32_t)lrintf(Sat(c.y) * 255.0f);
   const uint32_t b = (uint32_t)lrintf(Sat(c.z) * 255.0f);
   return (r << 16) | (g << 8) | b;
}

static bool
AnyNan(Vec c)
{
   return c.x != c.x || c.y != c.y || c.z != c.z;
}

/* 运行时着色器整段：r10 从全局环境 × 材质环境 + 自发光起（探针里全 0），
 * 逐盏灯累加，oD0 = sat(r10)。 */
static Vec
RunShader(MathMode m, const Light *lights, unsigned n, const Vertex &v)
{
   Vec r10 = V(0.0f, 0.0f, 0.0f);
   for (unsigned i = 0; i < n; ++i)
      LightBlock(m, lights[i], v, &r10);
   return r10;
}

/* D3D9 固定功能的漫反射公式 [网页: https://learn.microsoft.com/windows/win32/direct3d9/
 * attenuation-and-spotlight-factor、https://learn.microsoft.com/windows/win32/direct3d9/
 * diffuse-lighting]：Diffuse = sum(Cd * Ld * (N.Ldir) * Atten * Spot)；
 * rho > cos(Theta/2) 时 Spot = 1，rho <= cos(Phi/2) 时 Spot = 0，其余
 * ((rho - cos(Phi/2)) / (cos(Theta/2) - cos(Phi/2)))^Falloff。 */
static Vec
Reference(const Light *lights, unsigned n, const Vertex &v)
{
   Vec sum = V(0.0f, 0.0f, 0.0f);
   for (unsigned i = 0; i < n; ++i) {
      const Light &l = lights[i];
      Vec L;
      float atten = 1.0f, spot = 1.0f;
      if (l.type == Light::DIRECTIONAL) {
         L = Neg(l.direction);
      } else {
         Vec d = V(l.position.x - v.pos.x, l.position.y - v.pos.y,
                   l.position.z - v.pos.z);
         const float dist = sqrtf(Dot(d, d));
         L = V(d.x / dist, d.y / dist, d.z / dist);
         atten = dist <= l.range
                    ? 1.0f / (l.atten0 + l.atten1 * dist + l.atten2 * dist * dist)
                    : 0.0f;
         if (l.type == Light::SPOT) {
            const float rho = Dot(L, Neg(l.direction));
            if (rho > l.cos_half_theta)
               spot = 1.0f;
            else if (rho <= l.cos_half_phi)
               spot = 0.0f;
            else
               spot = powf((rho - l.cos_half_phi) /
                              (l.cos_half_theta - l.cos_half_phi),
                           l.falloff);
         }
      }
      const float ndotl = fmaxf(Dot(v.normal, L), 0.0f);
      const float k = ndotl * atten * spot;
      sum = V(sum.x + v.color.x * l.diffuse.x * k,
              sum.y + v.color.y * l.diffuse.y * k,
              sum.z + v.color.z * l.diffuse.z * k);
   }
   return sum;
}

int
main()
{
   /* 1. 钳位界与参考算式 */
   {
      CHECK(D3D9_NONLEGACY_CLAMP_MAX == FLT_MAX / 2.0f);
      CHECK(d3d9_nonlegacy_rcp(0.0f) == D3D9_NONLEGACY_CLAMP_MAX);
      CHECK(d3d9_nonlegacy_rcp(-0.0f) == -D3D9_NONLEGACY_CLAMP_MAX);
      CHECK(d3d9_nonlegacy_rcp(2.0f) == 0.5f);
      CHECK(d3d9_nonlegacy_clamp(INFINITY) == D3D9_NONLEGACY_CLAMP_MAX);
      CHECK(d3d9_nonlegacy_clamp(-INFINITY) == -D3D9_NONLEGACY_CLAMP_MAX);
      CHECK(d3d9_nonlegacy_clamp(NAN) == D3D9_NONLEGACY_CLAMP_MAX);
      CHECK(d3d9_nonlegacy_clamp(1.0f) == 1.0f);
      CHECK(d3d9_nonlegacy_pow(0.0f, 0.0f) == 1.0f);
      CHECK(d3d9_nonlegacy_pow(-2.0f, 2.0f) == 4.0f);
      CHECK(d3d9_nonlegacy_pow(1.0e30f, 2.0f) == D3D9_NONLEGACY_CLAMP_MAX);
      CHECK(d3d9_nonlegacy_pow(INFINITY, 1.0f) == D3D9_NONLEGACY_CLAMP_MAX);
      CHECK(d3d9_nonlegacy_pow(0.0f, -1.0f) == D3D9_NONLEGACY_CLAMP_MAX);
      /* 夹过的值乘 0 仍是 0：这就是钳位要守住的规则。 */
      CHECK(d3d9_nonlegacy_rcp(0.0f) * 0.0f == 0.0f);
      CHECK(d3d9_nonlegacy_pow(INFINITY, 1.0f) * 0.0f == 0.0f);
   }

   const Vertex vtx = { V(0.0f, 0.0f, 0.5f), V(0.0f, 0.0f, -1.0f),
                        V(1.0f, 1.0f, 1.0f) };

   /* 2. 探针 -ff2 第 2 项 spot：聚光灯绿，Falloff 1。 */
   {
      const Light spot = ProbeLight(Light::SPOT, V(0.0f, 1.0f, 0.0f), 1.0f);
      /* Theta == Phi：两个余弦逐位相同，运行时着色器的 rcp 输入恰为 0。 */
      CHECK(spot.cos_half_theta - spot.cos_half_phi == 0.0f);
      CHECK(Pack(Reference(&spot, 1, vtx)) == 0x0000ff00u);
      const Vec now = RunShader(MATH_NONLEGACY, &spot, 1, vtx);
      CHECK(!AnyNan(now));
      CHECK(Pack(now) == 0x0000ff00u);
      const Vec ieee = RunShader(MATH_IEEE, &spot, 1, vtx);
      CHECK(AnyNan(ieee));
      CHECK(Pack(ieee) == 0x00000000u);   /* 开发板实测（WARP）0x00000000 */
   }

   /* 3. 探针 -ff2 第 3 项 multi：方向红、点绿、聚光蓝，三者相加白。 */
   {
      const Light lights[3] = {
         ProbeLight(Light::DIRECTIONAL, V(1.0f, 0.0f, 0.0f), 1.0f),
         ProbeLight(Light::POINT, V(0.0f, 1.0f, 0.0f), 1.0f),
         ProbeLight(Light::SPOT, V(0.0f, 0.0f, 1.0f), 1.0f),
      };
      CHECK(Pack(Reference(lights, 3, vtx)) == 0x00ffffffu);
      const Vec now = RunShader(MATH_NONLEGACY, lights, 3, vtx);
      CHECK(!AnyNan(now));
      CHECK(Pack(now) == 0x00ffffffu);
      const Vec ieee = RunShader(MATH_IEEE, lights, 3, vtx);
      CHECK(AnyNan(ieee));
      CHECK(Pack(ieee) == 0x00000000u);   /* 开发板实测（WARP）0x00000000 */
      /* 只有方向光与点光源时 IEEE 规则也对：NaN 只从聚光因子来。 */
      CHECK(Pack(RunShader(MATH_IEEE, lights, 2, vtx)) == 0x00ffff00u);
   }

   /* 4. Falloff 2、Theta == Phi：锥内与锥外各一个顶点。 */
   {
      const Light spot = ProbeLight(Light::SPOT, V(0.0f, 1.0f, 0.0f), 2.0f);
      CHECK(Pack(Reference(&spot, 1, vtx)) == 0x0000ff00u);
      const Vec rcp_only = RunShader(MATH_CLAMP_RCP, &spot, 1, vtx);
      CHECK(AnyNan(rcp_only));
      CHECK(Pack(rcp_only) == 0x00000000u);
      const Vec now = RunShader(MATH_NONLEGACY, &spot, 1, vtx);
      CHECK(!AnyNan(now));
      CHECK(Pack(now) == 0x0000ff00u);

      /* 锥外：顶点偏到 (0.6, 0, 0.5)，从灯看去与轴夹角约 50°，超出半角 45°。
       * 法线朝灯，N.L > 0，只靠聚光因子把它关掉。 */
      const Vertex off = { V(0.6f, 0.0f, 0.5f), V(-0.6f, 0.0f, -0.5f),
                           V(1.0f, 1.0f, 1.0f) };
      CHECK(Pack(Reference(&spot, 1, off)) == 0x00000000u);
      const Vec off_now = RunShader(MATH_NONLEGACY, &spot, 1, off);
      CHECK(!AnyNan(off_now));
      CHECK(Pack(off_now) == 0x00000000u);
   }

   if (g_failures) {
      fprintf(stderr, "D3D9NonLegacyMath_test: %d failure(s)\n", g_failures);
      return 1;
   }
   printf("D3D9NonLegacyMath_test: OK\n");
   return 0;
}
