/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * AdapterPvQuery.h --
 *    D3D10/11 前端（Adapter.cpp 的半虚拟化识别）与 D3D9 视频（D3D9VideoCaps.cpp 的
 *    0xE08 读数前找适配器）共用的一次适配器读数：经 D3DKMTQueryAdapterInfo 取
 *    适配器类型（排间接显示设备、取渲染位与显示位）与本驱动的私有应答头（认
 *    'QKGR'），填成 UmdPolicy.h 的 PvAdapterEntry，判定交给同一头的
 *    ClassifyPvAdapterEntry（与 kmod 的 pan_wddm_kmod_adapter_verdict 同一规则：
 *    本驱动回 'QKGR' 但 RenderSupported=0 的是显示侧）。
 *
 *    查询入口由调用方给（两侧都按名字从 gdi32 取 D3DKMTQueryAdapterInfo：本库的
 *    D3DKMT.cpp 把同名导出做成桩，静态引用会落到桩上）。类型查询失败时位域不可读，
 *    仍按应答头判。
 *
 *    两侧在认出本 GPU 渲染适配器、关掉它的句柄之前，还在它上面查一次节点元数据
 *    （AdapterPvQueryNodes），按名字记下各视频单元的节点序（VideoCaps.h 的节点
 *    映射）。
 *
 *    依赖：<d3dkmthk.h>、rk3588gpu_wddm.h（RKG_QAI_PRIV_HDR）、UmdPolicy.h、
 *    VideoCaps.h（节点映射）与 Debug.h（DebugPrintf），包含本头之前先包含它们。
 * 文档：VRT-GST-D3D
 */
#pragma once

#include <stdint.h>
#include <string.h>

/* 一个适配器的两次查询。请求头与 kmod 相同：Magic + Version + Type，256 字节
 * 缓冲。应答头与请求头分开解析，查询失败时不把请求里的 magic 当应答。 */
static inline void
AdapterPvQueryEntry(PFND3DKMT_QUERYADAPTERINFO query_adapter_info,
                    D3DKMT_HANDLE hAdapter, unsigned luid_high, unsigned luid_low,
                    unsigned sources, d3d10umd_policy::PvAdapterEntry *out)
{
   D3DKMT_QUERYADAPTERINFO q;
   D3DKMT_ADAPTERTYPE type;
   NTSTATUS nt;
   uint8_t buf[256];
   RKG_QAI_PRIV_HDR h, reply;

   memset(out, 0, sizeof *out);
   out->luid_high = luid_high;
   out->luid_low = luid_low;
   out->sources = sources;

   memset(&type, 0, sizeof type);
   memset(&q, 0, sizeof q);
   q.hAdapter = hAdapter;
   q.Type = KMTQAITYPE_ADAPTERTYPE;
   q.pPrivateDriverData = &type;
   q.PrivateDriverDataSize = sizeof type;
   nt = query_adapter_info(&q);
   out->type_nt = (long)nt;
   if (nt == 0) {
      out->type_value = (unsigned)type.Value;
      out->indirect = type.IndirectDisplayDevice != 0;
      out->paravirtualized = type.Paravirtualized != 0;
      out->render_supported = type.RenderSupported != 0;
      out->display_supported = type.DisplaySupported != 0;
   }

   memset(buf, 0, sizeof buf);
   memset(&h, 0, sizeof h);
   h.Magic = RKG_QAI_PRIV_MAGIC;
   h.Version = (uint16_t)RKG_QAI_PRIV_VERSION;
   h.Type = (uint16_t)RKG_QAI_VERSION;
   memcpy(buf, &h, sizeof h);

   memset(&q, 0, sizeof q);
   q.hAdapter = hAdapter;
   q.Type = KMTQAITYPE_UMDRIVERPRIVATE;
   q.pPrivateDriverData = buf;
   q.PrivateDriverDataSize = (UINT)sizeof buf;
   nt = query_adapter_info(&q);
   out->priv_nt = (long)nt;
   if (nt == 0) {
      memset(&reply, 0, sizeof reply);
      memcpy(&reply, buf, sizeof reply);
      out->priv_magic = reply.Magic;
   }
}

/* 在认出的本 GPU 渲染适配器上查一次节点元数据的结果，按原值交调用方存进自己的
 * 适配器记录（D3D11 的 struct Adapter、D3D9 的 D3D9VideoCaps）。read 为真表示发过
 * 查询；map 是节点映射；queried 是答复了的节点个数（节点序 1 起）；stop_nt 是停下
 * 的那一次查询的返回值（查满 63 个节点都答复时为 0）；unknown 是名字不在名字表的
 * 节点个数。 */
struct AdapterPvNodes
{
   bool                          read;
   d3d10umd_vidcaps::VideoNodeMap map;
   unsigned                      queried;
   unsigned                      stop_nt;
   unsigned                      unknown;
};

/* 节点映射里拒收的两种原因各写第一次（每个包含本头的文件一份：D3D11 与 D3D9 两侧
 * 各写各的）。几个线程可能同时打开适配器，用互锁操作定一个写的人。 */
static volatile LONG adapter_pv_node_refused[2];

/* 按节点序 1、2、3…… 查 KMTQAITYPE_NODEMETADATA，查到第一个失败为止（节点序 0 是
 * 3D 节点，不查）。NodeOrdinalAndAdapterIndex 低 16 位是节点序、高 16 位是物理
 * 适配器序（取 0）[SDK: shared/d3dkmdt.h 的 D3DKMT_NODEMETADATA]。FriendlyName 是
 * WCHAR[32]（DXGK_MAX_METADATA_NAME_LENGTH）[SDK: shared/d3dkmdt.h 的 DXGK_NODEMETADATA]，可能没有
 * 结尾 0，先截到 32 个字符再按 UTF-8 转成窄字符串；转换失败按空名。每个节点交
 * VideoCaps.h 的 VideoNodeMapAdd：引擎类型不符与重复写一行（对象、字段、取值与
 * 期望值，同一原因只写第一次），名字不认识只计数。who 是日志行的前缀。hAdapter
 * 由调用方打开与关闭。 */
static inline void
AdapterPvQueryNodes(PFND3DKMT_QUERYADAPTERINFO query_adapter_info,
                    D3DKMT_HANDLE hAdapter, const char *who, AdapterPvNodes *out)
{
   using namespace d3d10umd_vidcaps;

   memset(out, 0, sizeof *out);
   out->read = true;
   out->map = VideoNodeMapEmpty();
   for (unsigned ordinal = 1u; ordinal < (unsigned)VIDEO_NODE_QUERY_MAX; ++ordinal) {
      D3DKMT_QUERYADAPTERINFO q;
      D3DKMT_NODEMETADATA md;
      WCHAR wname[DXGK_MAX_METADATA_NAME_LENGTH + 1];
      char name[DXGK_MAX_METADATA_NAME_LENGTH * 4 + 1];
      NTSTATUS nt;

      memset(&md, 0, sizeof md);
      md.NodeOrdinalAndAdapterIndex = ordinal;   /* 高 16 位：物理适配器序 0 */
      memset(&q, 0, sizeof q);
      q.hAdapter = hAdapter;
      q.Type = KMTQAITYPE_NODEMETADATA;
      q.pPrivateDriverData = &md;
      q.PrivateDriverDataSize = (UINT)sizeof md;
      nt = query_adapter_info(&q);
      /* 按 NT_SUCCESS 的语义判失败：只有负值是错误码，0 与正值（成功与提示类状态）
       * 都算答复了。 */
      if (nt < 0) {
         out->stop_nt = (unsigned)nt;
         break;
      }
      out->queried++;

      memcpy(wname, md.NodeData.FriendlyName, sizeof md.NodeData.FriendlyName);
      wname[DXGK_MAX_METADATA_NAME_LENGTH] = L'\0';
      if (WideCharToMultiByte(CP_UTF8, 0, wname, -1, name, (int)sizeof name,
                              NULL, NULL) <= 0)
         name[0] = '\0';

      const uint32_t type = (uint32_t)md.NodeData.EngineType;
      const VideoNodeName *known = FindVideoNodeName(name);
      const uint32_t first = known ? VideoNodeOrdinal(out->map, known->unit) : 0u;
      const VideoNodeAddResult r = VideoNodeMapAdd(&out->map, name, type, ordinal);

      if (r == VIDEO_NODE_ADD_UNKNOWN) {
         out->unknown++;
      } else if (r == VIDEO_NODE_ADD_TYPE_MISMATCH) {
         if (InterlockedCompareExchange(&adapter_pv_node_refused[0], 1, 0) == 0)
            DebugPrintf("%s: video node map REJECT object=node ordinal=%u name=\"%s\" "
                        "field=EngineType value=%u expected=%u -> the node is not "
                        "mapped\n", who, ordinal, name, (unsigned)type,
                        (unsigned)known->engineType);
      } else if (r == VIDEO_NODE_ADD_DUPLICATE) {
         if (InterlockedCompareExchange(&adapter_pv_node_refused[1], 1, 0) == 0)
            DebugPrintf("%s: video node map REJECT object=node ordinal=%u name=\"%s\" "
                        "field=FriendlyName value=duplicate first-ordinal=%u -> the "
                        "first node is kept\n", who, ordinal, name, (unsigned)first);
      }
   }
}

/* D3D9 读视频状态时找的适配器的 LUID。D3D9 的适配器回调给不出 LUID：
 * D3DDDICB_QUERYADAPTERINFO 与 D3DDDICB_QUERYADAPTERINFO2 只有私有数据缓冲与三种
 * 查询类型 [SDK: um/d3dumddi.h]，运行时打开的那台适配器的 LUID 只能由内核驱动在
 * UMDRIVERPRIVATE 的私有应答里带出（契约头 rk3588gpu_uapi.h 的 struct
 * rkgpu_qai_version 末尾 8 字节，D3D9 的 OpenAdapter 读，解析在 UmdPolicy.h 的
 * ParsePvQaiLuid）。valid 为假表示没有读到。 */
struct AdapterPvLuid
{
   bool     valid;
   unsigned high;
   unsigned low;
};

/* 枚举到的一项要不要取：只取本驱动的渲染侧（ClassifyPvAdapterEntry 判 OURS）；
 * 读到了 LUID 时只取 LUID 相同的那一台（多台本驱动的适配器时不会取错），没读到
 * 时任何一台本驱动的渲染侧都可取。纯函数。 */
static inline bool
AdapterPvPick(const d3d10umd_policy::PvAdapterEntry &e, const AdapterPvLuid &want)
{
   if (d3d10umd_policy::ClassifyPvAdapterEntry(e) != d3d10umd_policy::PV_ENTRY_OURS)
      return false;
   if (!want.valid)
      return true;
   return e.luid_high == want.high && e.luid_low == want.low;
}

/* 一次枚举的全部项里取哪一台：按枚举次序取第一项 AdapterPvPick 为真的，回它的
 * 下标；没有可取的返回 count。没读到 LUID 时因此是枚举次序的第一台本驱动渲染侧。
 * 纯函数。 */
static inline unsigned
AdapterPvPickIndex(const d3d10umd_policy::PvAdapterEntry *entries, unsigned count,
                   const AdapterPvLuid &want)
{
   for (unsigned i = 0; i < count; i++) {
      if (AdapterPvPick(entries[i], want))
         return i;
   }
   return count;
}
