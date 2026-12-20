/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 两个前端共用的共享描述块在 C++ 里也能包含、调用的证明（meson test，只 x64
 * host）。头只含标准头，D3D 用户态驱动是 C++ 编译单元，因此同一份头的
 * static_assert、struct、打包与核对都要在 C++11 下成立。本文件只做一次打包与一次
 * 核对，字段取值与 C 版单测的合格值相同（开发板实测的 dwm 共享面）。
 * 文档：D12-SHR-RES
 */

#include "pan_wddm_shared_desc.h"

#include <cstdio>
#include <cstring>

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         std::fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);              \
         fails++;                                                            \
      }                                                                      \
   } while (0)

int
main()
{
   pan_wddm_shared_head head;
   pan_wddm_shared_desc desc;
   unsigned char priv[PAN_WDDM_SHARED_PRIV_BYTES];
   const char *field = nullptr;
   const char *reason = nullptr;

   std::memset(&head, 0, sizeof(head));
   head.magic = PAN_WDDM_SHARED_HEAD_MAGIC;
   head.version = PAN_WDDM_SHARED_HEAD_VERSION;
   head.width = 1920;
   head.height = 1080;
   head.pitch = 7680;
   head.format = 87; /* B8G8R8A8_UNORM */
   head.bind_flags = PAN_WDDM_SHARED_BIND_SHADER_RESOURCE |
                     PAN_WDDM_SHARED_BIND_RENDER_TARGET |
                     PAN_WDDM_SHARED_BIND_PRESENT;
   head.misc_flags = PAN_WDDM_SHARED_MISC_SHARED;
   head.mip_levels = 1;
   head.array_size = 1;
   head.sample_count = 1;
   head.modifier = PAN_WDDM_SHARED_MOD_LINEAR;

   std::memset(&desc, 0, sizeof(desc));
   desc.magic = PAN_WDDM_SHARED_DESC_MAGIC;
   desc.version = PAN_WDDM_SHARED_DESC_VERSION;
   desc.size = static_cast<uint16_t>(sizeof(desc));
   desc.flags = PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE |
                PAN_WDDM_SHARED_DESC_F_HEAD_VALID;
   desc.heap_byte_size = 8294400;
   desc.heap_alignment = 65536;
   desc.heap_memory_pool = PAN_WDDM_SHARED_MEMORY_POOL_L1;
   desc.heap_cpu_page_property = PAN_WDDM_SHARED_CPU_PAGE_NOT_AVAILABLE;
   desc.heap_flags = 0x2u | 0x20u;
   desc.resource_type = PAN_WDDM_SHARED_RT_TEXTURE2D;
   desc.format = 87;
   desc.width = 1920;
   desc.height = 1080;
   desc.depth_or_array_size = 1;
   desc.mip_levels = 1;
   desc.sample_count = 1;
   desc.layout = PAN_WDDM_SHARED_TEXTURE_LAYOUT_ROW_MAJOR;
   desc.resource_flags = 0x1u | 0x10u;
   desc.plane_count = 1;
   desc.layout_class = PAN_WDDM_SHARED_LAYOUT_LINEAR;
   desc.modifier = PAN_WDDM_SHARED_MOD_LINEAR;
   desc.image_size = 8294400;
   desc.row_pitch = 7680;

   CHECK(pan_wddm_shared_priv_pack(&head, &desc, priv, sizeof(priv)) == 1);
   CHECK(std::memcmp(priv, &head, PAN_WDDM_SHARED_HEAD_BYTES) == 0);
   CHECK(pan_wddm_shared_desc_check(priv + PAN_WDDM_SHARED_HEAD_BYTES,
                                    sizeof(desc), 8388608, &field, nullptr,
                                    &reason) == 1);
   CHECK(field == nullptr && reason == nullptr);

   std::printf("pan_wddm_shared_desc_test_cpp: %s (%d checks failed)\n",
               fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
