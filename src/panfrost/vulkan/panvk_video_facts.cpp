/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-VKV-DEC、VID-VKV-ENC

/*
 * Vulkan 视频事实的读取。
 *
 * 物理设备初始化时经已打开的 WDDM kmod 设备读一次（panvk_video.h 的
 * struct panvk_video_facts），此后只读不改。四件只读的事：
 *   1. 节点映射：按节点序 1、2、3…… 在已打开的适配器上查
 *      KMTQAITYPE_NODEMETADATA，按节点元数据的 FriendlyName 与 EngineType 认出
 *      视频单元（公共层 vcore_c_node_map_add 的判定）。
 *   2. 一次 0xE08 VIDEO_STATE：信封的填写与读数解析经 C 外壳 vcore_c.h。
 *   3. 适配器键的四个专利开关（两个解码、两个编码）：KMTQAITYPE_QUERYREGISTRY
 *      的 REG_DWORD，归类与公共层 VideoCaps.h 的 SwitchKind 同值。
 *   4. 实验开关 RK_VK_VIDEO（不设与其它取值不影响，只有 "0" 关闭全部视频能力）。
 *
 * 不再枚举适配器、不按名取 gdi32：PanVK 已按 LUID 打开适配器，适配器句柄与传输
 * 表就在 kmod 设备里（D3D12 一侧的做法是因为它的适配器对象没有 LUID）。
 *
 * 读失败的项按"没有"处理（节点序 0、开关 kind = MISSING、e08_ok 假），失败的
 * 步骤与原因记在事实里，读完写一行汇总。不是 KMT 传输（D3D12 的内部设备，它的
 * 适配器句柄为 0）时不读，事实为"没有视频"。
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

#include "panvk_video_rules.h"

#include "util/log.h"

/* pan_wddm_kmod_priv.h 与 pan_wddm_xport.h 会带进 windows.h 与 d3dkmthk.h
 * （同 kmod 的约定）。两份头没有 extern "C" 守卫，不能整体按 C 链接包含（它们带进
 * 的 util 头有模板）；本文件只读设备结构与传输表，Escape 经传输表的函数指针调用，
 * 不按名字调 kmod 的 C 入口。 */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "lib/kmod/pan_wddm_kmod_priv.h"
#include "lib/kmod/pan_wddm_xport.h"

/* 节点元数据里 FriendlyName 的长度（DXGK_MAX_METADATA_NAME_LENGTH）。 */
#define PANVK_VIDEO_NODE_NAME_MAX 32
#define PANVK_VIDEO_NODE_QUERY_MAX 64

/* 适配器键查询的回执状态（D3DDDI_QUERYREGISTRY_INFO.Status 的取值）。 */
enum panvk_video_reg_status {
   PANVK_VIDEO_REG_STATUS_SUCCESS = 0,
   PANVK_VIDEO_REG_STATUS_BUFFER_OVERFLOW = 1,
   PANVK_VIDEO_REG_STATUS_FAIL = 2,
};

/* 节点映射里拒收的两种原因各写第一次；同一进程可能建多个物理设备，不加锁只用
 * 互锁定一个写的人。 */
static volatile LONG panvk_video_node_refused[2];

/* 0xE08 读不到与 RK_VK_VIDEO 取值不认识：同一原因只写第一次，之后只计数。 */
static unsigned panvk_video_e08_fail_calls;
static unsigned panvk_video_env_unknown_calls;

static struct panvk_video_switch_fact
panvk_video_read_switch(struct pan_wddm_kmod_dev *wdev, const WCHAR *name)
{
   struct {
      D3DDDI_QUERYREGISTRY_INFO info;
      BYTE extra[8];
   } q;
   D3DKMT_QUERYADAPTERINFO query;
   struct panvk_video_switch_fact out = {
      .kind = PANVK_VIDEO_SWITCH_CALL_FAILED,
      .value = 0,
   };
   NTSTATUS nt;

   memset(&q, 0, sizeof(q));
   q.info.QueryType = (D3DDDI_QUERYREGISTRY_TYPE)1; /* QUERY_REG_TYPE_ADAPTERKEY */
   q.info.QueryFlags.Value = 0;
   q.info.ValueType = REG_DWORD;
   q.info.PhysicalAdapterIndex = 0;
   memcpy(q.info.ValueName, name, (wcslen(name) + 1) * sizeof(WCHAR));

   memset(&query, 0, sizeof(query));
   query.hAdapter = wdev->hAdapter;
   query.Type = KMTQAITYPE_QUERYREGISTRY;
   query.pPrivateDriverData = &q;
   query.PrivateDriverDataSize = sizeof(q);

   nt = wdev->xport->query_adapter_info(wdev->xctx, &query);
   if (nt != 0) {
      if ((uint32_t)nt == 0xc0000034u) /* STATUS_OBJECT_NAME_NOT_FOUND */
         out.kind = PANVK_VIDEO_SWITCH_MISSING;
      else if ((uint32_t)nt == 0xc000000du) /* STATUS_OBJECT_TYPE_MISMATCH */
         out.kind = PANVK_VIDEO_SWITCH_WRONG_TYPE;
      else
         out.kind = PANVK_VIDEO_SWITCH_CALL_FAILED;
      return out;
   }

   if ((uint32_t)q.info.Status == PANVK_VIDEO_REG_STATUS_SUCCESS &&
       q.info.OutputValueSize == 4) {
      out.value = (uint32_t)q.info.OutputDword;
      out.kind = out.value == 1 ? PANVK_VIDEO_SWITCH_ON
                                : PANVK_VIDEO_SWITCH_OFF_VALUE;
      return out;
   }
   if ((uint32_t)q.info.Status == PANVK_VIDEO_REG_STATUS_SUCCESS ||
       (uint32_t)q.info.Status == PANVK_VIDEO_REG_STATUS_BUFFER_OVERFLOW) {
      /* 长度不是 4：这个值不是 REG_DWORD（回执只给字节数，不给注册表类型）。 */
      out.kind = PANVK_VIDEO_SWITCH_WRONG_TYPE;
      return out;
   }
   if ((uint32_t)q.info.Status == PANVK_VIDEO_REG_STATUS_FAIL) {
      out.kind = PANVK_VIDEO_SWITCH_MISSING;
      return out;
   }
   out.kind = PANVK_VIDEO_SWITCH_BAD_STATUS;
   return out;
}

static void
panvk_video_read_nodes(struct pan_wddm_kmod_dev *wdev,
                       struct panvk_video_facts *out)
{
   struct VcoreCNodeMap map;

   memset(&map, 0, sizeof(map));
   out->nodes_read = 1;

   for (unsigned ordinal = 1; ordinal < PANVK_VIDEO_NODE_QUERY_MAX; ordinal++) {
      D3DKMT_QUERYADAPTERINFO query;
      D3DKMT_NODEMETADATA md;
      WCHAR wname[PANVK_VIDEO_NODE_NAME_MAX + 1];
      char name[PANVK_VIDEO_NODE_NAME_MAX * 4 + 1];
      NTSTATUS nt;
      int add_result;

      memset(&md, 0, sizeof(md));
      md.NodeOrdinalAndAdapterIndex = ordinal; /* 高 16 位：物理适配器序 0 */
      memset(&query, 0, sizeof(query));
      query.hAdapter = wdev->hAdapter;
      query.Type = KMTQAITYPE_NODEMETADATA;
      query.pPrivateDriverData = &md;
      query.PrivateDriverDataSize = sizeof(md);

      nt = wdev->xport->query_adapter_info(wdev->xctx, &query);
      /* 只有负值是错误码：0 与正值（成功与提示类状态）都算答复了。 */
      if (nt < 0) {
         out->nodes_stop_nt = (uint32_t)nt;
         break;
      }
      out->nodes_queried++;

      memcpy(wname, md.NodeData.FriendlyName, sizeof(md.NodeData.FriendlyName));
      wname[PANVK_VIDEO_NODE_NAME_MAX] = L'\0';
      if (WideCharToMultiByte(CP_UTF8, 0, wname, -1, name, (int)sizeof(name),
                              NULL, NULL) <= 0)
         name[0] = '\0';

      add_result = vcore_c_node_map_add(&map, name,
                                        (uint32_t)md.NodeData.EngineType,
                                        ordinal);
      if (add_result == VCORE_C_NODE_ADD_TYPE_MISMATCH) {
         if (InterlockedCompareExchange(&panvk_video_node_refused[0], 1, 0) == 0)
            mesa_logw("video: node map reject (object=node ordinal=%u name=\"%s\" "
                      "field=EngineType value=%u) the node is not a video unit",
                      ordinal, name, (unsigned)md.NodeData.EngineType);
      } else if (add_result == VCORE_C_NODE_ADD_DUPLICATE) {
         if (InterlockedCompareExchange(&panvk_video_node_refused[1], 1, 0) == 0)
            mesa_logw("video: node map reject (object=node ordinal=%u name=\"%s\" "
                      "field=FriendlyName value=duplicate) the first node is kept",
                      ordinal, name);
      }
   }

   memcpy(out->node_ordinal, map.ordinal, sizeof(out->node_ordinal));
}

static void
panvk_video_read_e08(struct pan_wddm_kmod_dev *wdev,
                     struct panvk_video_facts *out,
                     char *why, size_t why_size)
{
   uint64_t buf[VCORE_C_E08_BUF_WORDS];
   D3DKMT_ESCAPE escape;
   struct VcoreCVideoState state;
   NTSTATUS nt;

   vcore_c_e08_request(buf);

   memset(&escape, 0, sizeof(escape));
   escape.hAdapter = wdev->hAdapter;
   escape.hDevice = wdev->hDevice;
   escape.Type = D3DKMT_ESCAPE_DRIVERPRIVATE;
   escape.pPrivateDriverData = buf;
   escape.PrivateDriverDataSize = (UINT)sizeof(buf);
   escape.hContext = 0;
   nt = wdev->xport->escape(wdev->xctx, &escape, 0);
   if (nt != 0) {
      out->e08_nt = (uint32_t)nt;
      out->e08_ok = 0;
      snprintf(why, why_size, "Escape 0x%04x nt=0x%08x",
               (unsigned)RKGPU_ESC_VIDEO_STATE, (unsigned)(uint32_t)nt);
      return;
   }

   vcore_c_e08_reply(buf, 0u, &state);
   out->e08_ok = state.ok ? 1 : 0;
   out->e08_nt = state.nt;
   out->e08_status = state.status;
   out->e08_backfill = state.backfill;
   out->e08_size = state.size;
   out->e08_version = state.version;
   out->e08_nodes = state.nodes;
   out->e08_video_enable = state.video_enable;
   out->e08_running = state.running;
   if (!state.ok)
      snprintf(why, why_size,
               "envelope status=0x%08x backfill=%u (at least %u expected)",
               (unsigned)state.status, (unsigned)state.backfill,
               (unsigned)64u);
}

static void
panvk_video_write_summary(const struct panvk_video_facts *facts)
{
   char node_map[256];
   char e08[96];
   char env[24];

   panvk_video_node_map_text(node_map, sizeof(node_map), facts);
   if (facts->e08_ok)
      e08[0] = '\0';
   else
      snprintf(e08, sizeof(e08), " e08-nt=0x%08x e08-status=0x%08x",
               (unsigned)facts->e08_nt, (unsigned)facts->e08_status);
   snprintf(env, sizeof(env), "%s",
            facts->env_on ? "on" : "off");

   mesa_logi("video: facts %s "
             "h264-switch=%s(%u) hevc-switch=%s(%u) "
             "enc-h264-switch=%s(%u) enc-hevc-switch=%s(%u) "
             "e08=%s%s backfill=%u size=%u ver=%u nodes=%u "
             "video-enable=%u running=%u rk-vk-video=%s%s%s",
             node_map,
             panvk_video_switch_kind_text(facts->sw[0].kind),
             (unsigned)facts->sw[0].value,
             panvk_video_switch_kind_text(facts->sw[1].kind),
             (unsigned)facts->sw[1].value,
             panvk_video_switch_kind_text(facts->sw[2].kind),
             (unsigned)facts->sw[2].value,
             panvk_video_switch_kind_text(facts->sw[3].kind),
             (unsigned)facts->sw[3].value,
             facts->e08_ok ? "read" : "read-failed", e08,
             (unsigned)facts->e08_backfill, (unsigned)facts->e08_size,
             (unsigned)facts->e08_version, (unsigned)facts->e08_nodes,
             (unsigned)facts->e08_video_enable, (unsigned)facts->e08_running,
             env, facts->fail_step[0] ? " fail-step=" : "",
             facts->fail_step);
}

void
panvk_video_facts_read(struct pan_kmod_dev *dev, struct panvk_video_facts *out)
{
   struct pan_wddm_kmod_dev *wdev;
   static const WCHAR *const switch_names[PANVK_VIDEO_SWITCH_COUNT] = {
      L"VideoDecodeH264", L"VideoDecodeHevc",
      L"VideoEncodeH264", L"VideoEncodeHevc",
   };
   char env_text[16];
   DWORD env_len;
   unsigned i;

   if (out == NULL)
      return;

   memset(out, 0, sizeof(*out));
   for (i = 0; i < PANVK_VIDEO_SWITCH_COUNT; i++)
      out->sw[i].kind = PANVK_VIDEO_SWITCH_MISSING;

   /* RK_VK_VIDEO：不设与其它取值都不影响，只有 "0" 关闭全部视频能力。 */
   env_len = GetEnvironmentVariableA("RK_VK_VIDEO", env_text,
                                     (DWORD)sizeof(env_text));
   const char *env = (env_len > 0 && env_len < sizeof(env_text)) ? env_text
                                                                 : NULL;
   out->env_on = panvk_video_env_switch_from_text(env, &out->env_known);
   if (env != NULL)
      snprintf(out->env_text, sizeof(out->env_text), "%s", env);
   if (!out->env_known) {
      if (panvk_video_env_unknown_calls++ == 0)
         mesa_logw("video: environment value RK_VK_VIDEO=\"%s\" is not 0 or 1; "
                   "it leaves video enabled",
                   out->env_text);
   }

   if (dev == NULL) {
      snprintf(out->fail_step, sizeof(out->fail_step), "transport");
      snprintf(out->fail_why, sizeof(out->fail_why),
               "no kmod device");
      return;
   }

   wdev = to_wddm_dev(dev);
   /* 回调传输（D3D12 内部设备）的适配器句柄为 0，没有可查的适配器；
    * KMT 传输的传输上下文为 NULL。两条同时成立才是本函数要读的那种设备。 */
   if (wdev->xport == NULL || wdev->hAdapter == 0 || wdev->xctx != NULL) {
      snprintf(out->fail_step, sizeof(out->fail_step), "transport");
      snprintf(out->fail_why, sizeof(out->fail_why),
               "not a KMT adapter (hAdapter=%u)", (unsigned)wdev->hAdapter);
      return;
   }

   panvk_video_read_nodes(wdev, out);

   {
      char why[192] = "";

      panvk_video_read_e08(wdev, out, why, sizeof(why));
      if (!out->e08_ok) {
         snprintf(out->fail_step, sizeof(out->fail_step), "e08");
         snprintf(out->fail_why, sizeof(out->fail_why), "%s", why);
         if (panvk_video_e08_fail_calls++ == 0)
            mesa_logw("video: facts e08 read failed (object=adapter "
                      "hAdapter=0x%x field=E08 value=0x%x) %s",
                      (unsigned)wdev->hAdapter, (unsigned)RKGPU_ESC_VIDEO_STATE,
                      why);
      }
   }

   for (i = 0; i < PANVK_VIDEO_SWITCH_COUNT; i++)
      out->sw[i] = panvk_video_read_switch(wdev, switch_names[i]);

   panvk_video_write_summary(out);
}

void
panvk_video_facts_fini(struct panvk_video_facts *out)
{
   if (out != NULL)
      memset(out, 0, sizeof(*out));
}
