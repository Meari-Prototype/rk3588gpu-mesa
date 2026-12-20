/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D9Query_test.cpp --
 *    D3D9Query.h 纯判定的 PC 单测——D3DDI 查询类型到
 *    gallium 查询的翻译、issue 标志与结果布局的逐值核对。
 *
 *    单测要求口径（
 *    未收到过查询入口调用——D3D9 用户态日志里没有一行 query 相关输出，
 *    没有实收值可回填，按 SDK 头逐值输入，实收值未验证（查询探针 -query）。
 *
 *    分组：
 *      1. QueryTypeToPipe：支持的五类逐值（EVENT/OCCLUSION/TIMESTAMP/
 *         TIMESTAMPDISJOINT/TIMESTAMPFREQ）；不支持的 SDK 类型逐值（VCACHE、
 *         RESOURCEMANAGER、VERTEXSTATS、DDISTATS、六种计时、D3D9Ex 的
 *         MEMORYPRESSURE [SDK: shared/d3d9types.h 的 D3DQUERYTYPE_MEMORYPRESSURE，DDI 头 Win7 档没有
 *         它]、设备相关计数器 0x40000000 [SDK: um/d3dumddi.h 的 D3DDDIQUERYTYPE]）；枚举外
 *         取值（0、1、2、3、19 之上的空档、0x7fffffff、0xffffffff）。
 *      2. QueryTypeIssueBegin：SDK 头把 OCCLUSION、TIMESTAMPDISJOINT 与六种
 *         计时类型（PIPELINETIMINGS～CACHEUTILIZATION）都标 D3DISSUE_BEGIN
 *         [SDK: um/d3dumddi.h 的 D3DDDIQUERYTYPE]；计时类型不在本前端支持集内，支持集
 *         五类里接受 D3DISSUE_BEGIN 的只有 OCCLUSION 与 TIMESTAMPDISJOINT。
 *         其余支持类型逐值核为否，枚举外为否。
 *      3. QueryTypeResultBytes：EVENT=BOOL(4)、OCCLUSION=DWORD(4)、
 *         TIMESTAMP=UINT64(8)、TIMESTAMPDISJOINT=BOOL(4)、TIMESTAMPFREQ=
 *         UINT64(8)（数据布局本机 SDK 头没有注释，口径见 D3D9Query.h，
 *         [推断]）；不支持的类型 0。
 *      4. 自洽：能翻译的类型必有结果布局，有结果布局的类型必能翻译——两边
 *         支持集一致，防止只改一半。
 *      5. 出参的宽度与取值（WriteQueryResult）：每类写的字节数等于第 3 组
 *         的布局、其余字节不访问；TIMESTAMPFREQ 恒 8 字节 10 亿（与纳秒时间戳
 *         同单位）。输入里的时间戳、遮挡计数与 0xdd 填充是开发板实测值——
 *         那次 -query 运行在 WARP（Microsoft Basic Render Driver）上，只借它的
 *         取值形态，本驱动的查询还没有开发板实收值。
 * 文档：D9-RES-QRY
 */

#include "D3D9Query.h"

#include <stdio.h>
#include <string.h>

static int g_failures;

#define CHECK(cond) \
   do { \
      if (!(cond)) { \
         fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #cond); \
         ++g_failures; \
      } \
   } while (0)

int
main()
{
   using namespace d3d10umd_d9query;

   /* 1. 类型翻译：支持的五类逐值。TIMESTAMPFREQ 与 TIMESTAMPDISJOINT 共用
    * 同一种 gallium 查询（频率从不连续查询的频率字段出，见 D3D9Query.h）。 */
   {
      CHECK(QueryTypeToPipe(QUERY_EVENT) == PIPE_QUERY_GPU_FINISHED);
      CHECK(QueryTypeToPipe(QUERY_OCCLUSION) ==
            PIPE_QUERY_OCCLUSION_COUNTER);
      CHECK(QueryTypeToPipe(QUERY_TIMESTAMP) == PIPE_QUERY_TIMESTAMP);
      CHECK(QueryTypeToPipe(QUERY_TIMESTAMPDISJOINT) ==
            PIPE_QUERY_TIMESTAMP_DISJOINT);
      CHECK(QueryTypeToPipe(QUERY_TIMESTAMPFREQ) ==
            PIPE_QUERY_TIMESTAMP_DISJOINT);
   }

   /* 1（续）：不支持的 SDK 类型逐值——全部回哨兵。 */
   {
      static const unsigned unsupported[] = {
         QUERY_VCACHE,
         QUERY_RESOURCEMANAGER,
         QUERY_VERTEXSTATS,
         QUERY_DDISTATS,
         QUERY_PIPELINETIMINGS,
         QUERY_INTERFACETIMINGS,
         QUERY_VERTEXTIMINGS,
         QUERY_PIXELTIMINGS,
         QUERY_BANDWIDTHTIMINGS,
         QUERY_CACHEUTILIZATION,
         /* D3D9Ex 才有的 MEMORYPRESSURE（API 层枚举 19）与 WDDM1_3 的设备
          * 相关计数器，Win7 档的 DDI 头不声明，按枚举外输入。 */
         19u,
         QUERY_COUNTER_DEVICE_DEPENDENT,
      };
      for (unsigned i = 0u; i < sizeof(unsupported) / sizeof(unsupported[0]);
           ++i) {
         CHECK(QueryTypeToPipe(unsupported[i]) == PIPE_QUERY_TYPES);
         CHECK(QueryTypeIssueBegin(unsupported[i]) == false);
         CHECK(QueryTypeResultBytes(unsupported[i]) == 0u);
      }
   }

   /* 1（续）：枚举外的取值——0（没设过）、1～3（SDK 枚举从 4 起）、20、21、
    * 100、0x7fffffff、0xffffffff（开发板见过的未定形态，虽未用于查询）。 */
   {
      static const unsigned out_of_enum[] = {
         0u, 1u, 2u, 3u, 20u, 21u, 100u, 0x7fffffffu, 0xffffffffu,
      };
      for (unsigned i = 0u; i < sizeof(out_of_enum) / sizeof(out_of_enum[0]);
           ++i) {
         CHECK(QueryTypeToPipe(out_of_enum[i]) == PIPE_QUERY_TYPES);
         CHECK(QueryTypeIssueBegin(out_of_enum[i]) == false);
         CHECK(QueryTypeResultBytes(out_of_enum[i]) == 0u);
      }
   }

   /* 2. issue 标志：支持集五类里只有遮挡与时间戳间断接受 D3DISSUE_BEGIN，
    * 其余三类只接受 D3DISSUE_END。 */
   {
      CHECK(QueryTypeIssueBegin(QUERY_EVENT) == false);
      CHECK(QueryTypeIssueBegin(QUERY_OCCLUSION) == true);
      CHECK(QueryTypeIssueBegin(QUERY_TIMESTAMP) == false);
      CHECK(QueryTypeIssueBegin(QUERY_TIMESTAMPDISJOINT) == true);
      CHECK(QueryTypeIssueBegin(QUERY_TIMESTAMPFREQ) == false);
   }

   /* 3. 结果布局：BOOL/DWORD/UINT64 按 D3D9 的收法 [推断，D3D9Query.h]。 */
   {
      CHECK(QueryTypeResultBytes(QUERY_EVENT) == sizeof(uint32_t));
      CHECK(QueryTypeResultBytes(QUERY_OCCLUSION) == sizeof(uint32_t));
      CHECK(QueryTypeResultBytes(QUERY_TIMESTAMP) == sizeof(uint64_t));
      CHECK(QueryTypeResultBytes(QUERY_TIMESTAMPDISJOINT) ==
            sizeof(uint32_t));
      CHECK(QueryTypeResultBytes(QUERY_TIMESTAMPFREQ) == sizeof(uint64_t));
   }

   /* 4. 自洽：支持集两边一致。 */
   {
      static const unsigned supported[] = {
         QUERY_EVENT,       QUERY_OCCLUSION,
         QUERY_TIMESTAMP,   QUERY_TIMESTAMPDISJOINT,
         QUERY_TIMESTAMPFREQ,
      };
      for (unsigned i = 0u; i < sizeof(supported) / sizeof(supported[0]);
           ++i) {
         CHECK(QueryTypeToPipe(supported[i]) != PIPE_QUERY_TYPES);
         CHECK(QueryTypeToPipe(supported[i]) < PIPE_QUERY_TYPES);
         CHECK(QueryTypeResultBytes(supported[i]) != 0u);
      }
      /* 全枚举扫一遍：除了支持集里的，其余一律回哨兵与 0——防止新增 SDK
       * 取值时被静默放过。 */
      for (unsigned type = 0u; type <= 32u; ++type) {
         bool in_supported = false;
         for (unsigned i = 0u; i < sizeof(supported) / sizeof(supported[0]);
              ++i)
            in_supported = in_supported || type == supported[i];
         if (!in_supported) {
            CHECK(QueryTypeToPipe(type) == PIPE_QUERY_TYPES);
            CHECK(QueryTypeResultBytes(type) == 0u);
         }
      }
      CHECK(QueryTypeToPipe(QUERY_COUNTER_DEVICE_DEPENDENT) ==
            PIPE_QUERY_TYPES);
   }

   /* 5. 出参的宽度与取值（WriteQueryResult）。出参先填 0xdd：开发板实测
    *    运行时给 TIMESTAMPFREQ 的出参在没人写时读回 0xdddddddddddddddd
    *    （探针 q_ts_freq 行，那次查询运行在 WARP 上），所以用同一填充核"写了
    *    几个字节、其余没访问"。 */
   {
      static const unsigned supported[] = {
         QUERY_EVENT,       QUERY_OCCLUSION,
         QUERY_TIMESTAMP,   QUERY_TIMESTAMPDISJOINT,
         QUERY_TIMESTAMPFREQ,
      };
      QueryResultSource src = {};
      src.u64 = 25781005523ull;   /* 开发板实测的时间戳取值 ts2（WARP） */
      src.disjoint = false;
      for (unsigned i = 0u; i < sizeof(supported) / sizeof(supported[0]);
           ++i) {
         unsigned char out[16];
         memset(out, 0xdd, sizeof(out));
         const unsigned n = WriteQueryResult(supported[i], src, out);
         CHECK(n == QueryTypeResultBytes(supported[i]));
         for (unsigned k = n; k < sizeof(out); ++k)
            CHECK(out[k] == 0xdd);
      }

      unsigned char out[16];
      uint64_t v64 = 0;
      uint32_t v32 = 0;

      /* TIMESTAMPFREQ：8 字节、每秒 10 亿，与 TIMESTAMP 的纳秒同单位；
       *    不取来源里的任何字段（来源全 0 或全 1 都一样）。 */
      memset(out, 0xdd, sizeof(out));
      CHECK(WriteQueryResult(QUERY_TIMESTAMPFREQ, src, out) == 8u);
      memcpy(&v64, out, sizeof(v64));
      CHECK(v64 == 1000000000ull);
      CHECK(v64 == TIMESTAMP_TICKS_PER_SECOND);
      CHECK(v64 != 0xddddddddddddddddull);
      /* 探针 q_ts_freq 的合理区间是 1e3～1e12 */
      CHECK(v64 >= 1000ull && v64 <= 1000000000000ull);
      QueryResultSource ones;
      ones.u64 = ~0ull;
      ones.disjoint = true;
      memset(out, 0xdd, sizeof(out));
      WriteQueryResult(QUERY_TIMESTAMPFREQ, ones, out);
      memcpy(&v64, out, sizeof(v64));
      CHECK(v64 == TIMESTAMP_TICKS_PER_SECOND);

      /* TIMESTAMP：8 字节原样。两次时间戳差按这个频率换算成秒：开发板
       *    实测的 delta=22680 计数若是纳秒，就是 22.68 微秒。 */
      memset(out, 0xdd, sizeof(out));
      CHECK(WriteQueryResult(QUERY_TIMESTAMP, src, out) == 8u);
      memcpy(&v64, out, sizeof(v64));
      CHECK(v64 == 25781005523ull);
      CHECK((25781005523ull - 25780982843ull) == 22680ull);

      /* OCCLUSION：4 字节，超 32 位截断；开发板实测的遮挡计数 5768。 */
      QueryResultSource occl = {};
      occl.u64 = 5768ull;
      memset(out, 0xdd, sizeof(out));
      CHECK(WriteQueryResult(QUERY_OCCLUSION, occl, out) == 4u);
      memcpy(&v32, out, sizeof(v32));
      CHECK(v32 == 5768u);
      occl.u64 = 0x100000005ull;
      WriteQueryResult(QUERY_OCCLUSION, occl, out);
      memcpy(&v32, out, sizeof(v32));
      CHECK(v32 == 5u);

      /* EVENT：4 字节 TRUE；TIMESTAMPDISJOINT：4 字节按不连续位。 */
      memset(out, 0xdd, sizeof(out));
      CHECK(WriteQueryResult(QUERY_EVENT, src, out) == 4u);
      memcpy(&v32, out, sizeof(v32));
      CHECK(v32 == 1u);
      CHECK(WriteQueryResult(QUERY_TIMESTAMPDISJOINT, src, out) == 4u);
      memcpy(&v32, out, sizeof(v32));
      CHECK(v32 == 0u);
      CHECK(WriteQueryResult(QUERY_TIMESTAMPDISJOINT, ones, out) == 4u);
      memcpy(&v32, out, sizeof(v32));
      CHECK(v32 == 1u);

      /* 不支持的类型（CreateQuery 已拒）：4 字节 0。出参不对齐也能写。 */
      memset(out, 0xdd, sizeof(out));
      CHECK(WriteQueryResult(QUERY_VCACHE, ones, out + 1) == 4u);
      CHECK(out[0] == 0xdd && out[1] == 0 && out[4] == 0 && out[5] == 0xdd);
      memset(out, 0xdd, sizeof(out));
      CHECK(WriteQueryResult(QUERY_TIMESTAMPFREQ, src, out + 3) == 8u);
      memcpy(&v64, out + 3, sizeof(v64));
      CHECK(v64 == TIMESTAMP_TICKS_PER_SECOND);
      CHECK(out[2] == 0xdd && out[11] == 0xdd);
   }

   if (g_failures) {
      fprintf(stderr, "D3D9Query_test: %d failure(s)\n", g_failures);
      return 1;
   }
   printf("D3D9Query_test: OK\n");
   return 0;
}
