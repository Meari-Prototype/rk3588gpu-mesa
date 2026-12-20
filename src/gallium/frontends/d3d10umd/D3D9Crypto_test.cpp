/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D9Crypto_test.cpp --
 *    D3D9Crypto.h 的 PC 单测：类型 42 的出参核对与清零、类型 43 的写 0
 *    判定、结构常量、GUID 成串、通道类型与证书类型的名字、十三个入口的
 *    原因串表。六组输入：
 *      1. 类型 42：DataSize 取 0、39、40、48、0xFFFFFFFF（本测试只在 x64
 *         主机运行，按 64 位档的 40 为界），前两个拒绝、后三个通过；pData
 *         为空一律拒绝。通过时前 sizeof 字节全 0，48 字节缓冲超出的部分
 *         保持输入时的 0xCD（结构外的部分不动）。
 *      2. 结构常量：64 位档 sizeof(D3DCONTENTPROTECTIONCAPS) 40、
 *         ProtectedMemorySize 偏移 32；32 位档 36 与 28（MSVC 的 x86 布局把
 *         8 字节整数对齐到 4）；DDICONTENTPROTECTIONCAPS 两档都是 32。
 *         D3D9Crypto.cpp 另有 static_assert 对 SDK 头核本 TU 的档位。
 *      3. GUID 成串：小端字节按 SDK 的 DEFINE_GUID 顺序。DXVA_NoEncrypt、
 *         D3DCRYPTOTYPE_AES128_CTR、D3D11_KEY_EXCHANGE_HW_PROTECTION、全 0 的
 *         GUID_NULL 与空指针。
 *      4. 名字：通道类型 0、1、2、3、4 与证书类型 0、1、2、3。开发板上
 *         运行时送的通道类型与证书类型尚未取得，按 SDK 头的枚举逐值输入；
 *         0、1 与枚举外的值按 unknown 记。
 *      5. 类型 43 的写 0 判定：DataSize 0、3 不写，4、8 写；pData 为空
 *         不写。
 *      6. 原因串表：十三项各一条、名字唯一、不含 deferred 与
 *         not implemented。
 * 文档：DSP-PROT-UCAPS
 */

#include "D3D9Crypto.h"

#include <stdio.h>
#include <string.h>

#include <stdint.h>

using namespace d3d10umd_d9crypto;

static unsigned g_checks;
static unsigned g_failures;

#define CHECK(cond) \
   do { \
      ++g_checks; \
      if (!(cond)) { \
         fprintf(stderr, "FAIL %s:%u: %s\n", __FILE__, __LINE__, #cond); \
         ++g_failures; \
      } \
   } while (0)

/* 四个 GUID 的小端字节（SDK 的 DEFINE_GUID 顺序，字节值取期望值脚本的
 * bytes_le 输出）。 */
static const uint8_t k_no_encrypt[16] = {
   0xd0, 0xbe, 0x81, 0x1b, 0xc7, 0xa0, 0xd3, 0x11,
   0xb9, 0x84, 0x00, 0xc0, 0x4f, 0x2e, 0x73, 0xc5,
};
static const uint8_t k_aes128_ctr[16] = {
   0x11, 0xd7, 0x6b, 0x9b, 0x74, 0x4f, 0xc9, 0x41,
   0x9e, 0x7b, 0x0b, 0xe2, 0xd7, 0xd9, 0x3b, 0x4f,
};
/* D3D11_KEY_EXCHANGE_HW_PROTECTION：D3D9 的入参里没有对应字段，只核对成串。 */
static const uint8_t k_key_exchange_hw_protection[16] = {
   0x8a, 0x0d, 0x17, 0xb1, 0x8d, 0x62, 0xa3, 0x4d,
   0xad, 0x3b, 0x82, 0xdd, 0xb0, 0x8b, 0x49, 0x70,
};
static const uint8_t k_guid_null[16] = { 0 };

/* 名字与原因串表要盖住的十三个入口。 */
static const char *const k_entry_names[] = {
   "CreateAuthenticatedChannel",
   "AuthenticatedChannelKeyExchange",
   "QueryAuthenticatedChannel",
   "ConfigureAuthenticatedChannel",
   "DestroyAuthenticatedChannel",
   "CreateCryptoSession",
   "CryptoSessionKeyExchange",
   "DestroyCryptoSession",
   "EncryptionBlt",
   "StartSessionKeyRefresh",
   "FinishSessionKeyRefresh",
   "GetEncryptionBltKey",
   "DecryptionBlt",
};

int
main(void)
{
   /* 1. 类型 42 的出参核对与清零。 */
   {
      static const struct {
         unsigned size;
         ContentProtectionCapsCheck want;
      } cases[] = {
         { 0u, CP_CAPS_TOO_SMALL },
         { 39u, CP_CAPS_TOO_SMALL },
         { 40u, CP_CAPS_OK },
         { 48u, CP_CAPS_OK },
         { 0xffffffffu, CP_CAPS_OK },
      };
      uint8_t buffer[48];

      for (unsigned c = 0; c < sizeof(cases) / sizeof(cases[0]); ++c) {
         memset(buffer, 0xcd, sizeof(buffer));
         const ContentProtectionCapsCheck got =
            ContentProtectionCapsCheckOf(buffer, cases[c].size);
         CHECK(got == cases[c].want);

         if (got == CP_CAPS_OK) {
            ContentProtectionCapsClear(buffer);
            for (unsigned i = 0; i < CONTENT_PROTECTION_CAPS_SIZE; ++i)
               CHECK(buffer[i] == 0);
            for (unsigned i = CONTENT_PROTECTION_CAPS_SIZE;
                 i < sizeof(buffer); ++i)
               CHECK(buffer[i] == 0xcd);
         } else {
            /* 拒绝时不访问出参。 */
            for (unsigned i = 0; i < sizeof(buffer); ++i)
               CHECK(buffer[i] == 0xcd);
         }
      }

      CHECK(ContentProtectionCapsCheckOf(NULL, 0u) == CP_CAPS_NO_DATA);
      CHECK(ContentProtectionCapsCheckOf(NULL, 40u) == CP_CAPS_NO_DATA);
      CHECK(ContentProtectionCapsCheckOf(NULL, 0xffffffffu) == CP_CAPS_NO_DATA);
   }

   /* 2. 结构常量：两档的值与按指针宽度选档。 */
   CHECK(CONTENT_PROTECTION_CAPS_X86_SIZE == 36u);
   CHECK(CONTENT_PROTECTION_CAPS_X64_SIZE == 40u);
   CHECK(CONTENT_PROTECTION_CAPS_X86_PROTECTED_MEMORY_OFFSET == 28u);
   CHECK(CONTENT_PROTECTION_CAPS_X64_PROTECTED_MEMORY_OFFSET == 32u);
   if (sizeof(void *) == 4) {
      CHECK(CONTENT_PROTECTION_CAPS_SIZE ==
            CONTENT_PROTECTION_CAPS_X86_SIZE);
      CHECK(CONTENT_PROTECTION_CAPS_PROTECTED_MEMORY_OFFSET ==
            CONTENT_PROTECTION_CAPS_X86_PROTECTED_MEMORY_OFFSET);
   } else {
      CHECK(CONTENT_PROTECTION_CAPS_SIZE ==
            CONTENT_PROTECTION_CAPS_X64_SIZE);
      CHECK(CONTENT_PROTECTION_CAPS_PROTECTED_MEMORY_OFFSET ==
            CONTENT_PROTECTION_CAPS_X64_PROTECTED_MEMORY_OFFSET);
   }
   CHECK(CONTENT_PROTECTION_INFO_SIZE == 32u);
   CHECK(CERTIFICATE_SIZE_BYTES == 4u);

   /* 3. GUID 成串：全 0 的串用于 GUID_NULL 与空指针。 */
   {
      char text[GUID_TEXT_SIZE];

      GuidText(k_no_encrypt, text);
      CHECK(strcmp(text, "{1B81BED0-A0C7-11D3-B984-00C04F2E73C5}") == 0);
      CHECK(strlen(text) == GUID_TEXT_SIZE - 1u);

      GuidText(k_aes128_ctr, text);
      CHECK(strcmp(text, "{9B6BD711-4F74-41C9-9E7B-0BE2D7D93B4F}") == 0);

      GuidText(k_key_exchange_hw_protection, text);
      CHECK(strcmp(text, "{B1170D8A-628D-4DA3-AD3B-82DDB08B4970}") == 0);

      GuidText(k_guid_null, text);
      CHECK(strcmp(text, "{00000000-0000-0000-0000-000000000000}") == 0);

      GuidText(NULL, text);
      CHECK(strcmp(text, "{00000000-0000-0000-0000-000000000000}") == 0);
   }

   /* 4. 通道类型与证书类型的名字。 */
   {
      static const char *const channel_names[] = {
         "unknown",      /* 0：枚举外 */
         "unknown",      /* 1：应用侧的 D3DAUTHENTICATEDCHANNEL_D3D9 */
         "DRIVER_SOFTWARE",
         "DRIVER_HARDWARE",
         "unknown",      /* 4：枚举外 */
      };
      static const char *const certificate_names[] = {
         "unknown",      /* 0：枚举外 */
         "AUTHENTICATED_CHANNEL",
         "CRYPTOSESSION",
         "unknown",      /* 3：枚举外 */
      };

      for (unsigned type = 0;
           type < sizeof(channel_names) / sizeof(channel_names[0]); ++type)
         CHECK(strcmp(ChannelTypeName(type), channel_names[type]) == 0);
      for (unsigned type = 0;
           type < sizeof(certificate_names) / sizeof(certificate_names[0]);
           ++type)
         CHECK(strcmp(CertificateTypeName(type), certificate_names[type]) == 0);
   }

   /* 5. 类型 43 的写 0 判定。 */
   {
      uint8_t buffer[8];

      memset(buffer, 0xcd, sizeof(buffer));
      CHECK(!CertificateSizeWritable(buffer, 0u));
      CHECK(!CertificateSizeWritable(buffer, 3u));
      CHECK(buffer[0] == 0xcd);   /* 判定为不写 */

      CHECK(CertificateSizeWritable(buffer, CERTIFICATE_SIZE_BYTES));
      CHECK(CertificateSizeWritable(buffer, 8u));

      CHECK(!CertificateSizeWritable(NULL, 4u));
      CHECK(!CertificateSizeWritable(NULL, 8u));
   }

   /* 6. 原因串表：十三项各一条、名字与上表逐项相同且两两不同、原因串
    *    不含 deferred 与 not implemented。 */
   {
      CHECK(CRYPTO_ENTRY_COUNT ==
            sizeof(k_entry_names) / sizeof(k_entry_names[0]));

      for (unsigned entry = 0; entry < CRYPTO_ENTRY_COUNT; ++entry) {
         const char *name = CryptoEntryName(entry);
         const char *reason = CryptoEntryReason(entry);

         CHECK(strcmp(name, k_entry_names[entry]) == 0);
         CHECK(reason && reason[0]);
         CHECK(strstr(reason, "deferred") == NULL);
         CHECK(strstr(reason, "not implemented") == NULL);
         for (unsigned other = entry + 1; other < CRYPTO_ENTRY_COUNT; ++other)
            CHECK(strcmp(name, CryptoEntryName(other)) != 0);
      }

      /* 枚举外的下标不越界。 */
      CHECK(strcmp(CryptoEntryName(CRYPTO_ENTRY_COUNT), "unknown") == 0);
      CHECK(strcmp(CryptoEntryReason(CRYPTO_ENTRY_COUNT),
                   "no hardware content protection") == 0);
   }

   if (g_failures) {
      fprintf(stderr, "D3D9Crypto_test: %u check(s) failed\n", g_failures);
      return 1;
   }
   printf("D3D9Crypto_test: all passed (%u checks)\n", g_checks);
   return 0;
}
