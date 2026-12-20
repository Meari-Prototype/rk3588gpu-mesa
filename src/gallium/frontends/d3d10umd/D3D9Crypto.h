/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D9Crypto.h --
 *    D3D9 内容保护的纯判定与文本（D3D9Crypto.cpp 与 D3D9Crypto_test.cpp
 *    调用）。四块：
 *      1. 类型 42（能力查询）的出参大小核对与清零：出参是
 *         D3DCONTENTPROTECTIONCAPS，本驱动没有硬件内容保护，前 sizeof 字节
 *         （64 位档 40、32 位档 36）全 0（Caps、KeyExchangeType、两项对齐与
 *         ProtectedMemorySize 都是出参，不清零就把运行时的原值交给应用）。
 *      2. 类型 43（证书大小）的写 0 判定：出参是一个 UINT，大小至少 4 字节
 *         且指针有效才写。
 *      3. GUID 的文本、通道类型与证书类型的名字：日志行用。
 *      4. 十三个入口的名字与原因串表：建认证通道与建加密会话的原因是
 *         "没有硬件内容保护"，其余十一项是"没有会话或通道"。
 *    不引 WDK 头（与 D3D9Caps.h 同一口径）：结构大小、偏移与枚举值写死并
 *    注明出处，D3D9Crypto.cpp 用 static_assert 对齐 SDK 头；GUID 用 16 字节
 *    小端数组表示，与 D3D9VideoCaps.h 的用法相同。
 * 文档：DSP-PROT-UCAPS
 */

#ifndef D3D10UMD_D3D9_CRYPTO_H
#define D3D10UMD_D3D9_CRYPTO_H

#include <stdint.h>
#include <stdio.h>
#include <string.h>

namespace d3d10umd_d9crypto {

/* ------------------------------------------------------------------ */
/* 1. 类型 42 的出参结构                                                */
/* ------------------------------------------------------------------ */

/* D3DCONTENTPROTECTIONCAPS [SDK: shared/d3d9caps.h]：Caps 4 字节、
 * KeyExchangeType 16 字节、BufferAlignmentStart 与 BlockAlignmentSize 各 4
 * 字节、ProtectedMemorySize 8 字节。32 位档（MSVC 的 x86 布局，clang-cl 同）
 * 把 8 字节整数对齐到 4：ProtectedMemorySize 在偏移 28、整结构 36 字节；
 * 64 位档对齐到 8：偏移 32、整结构 40 字节（MSVC 实测）。运行时按它自己
 * 那一档的 sizeof 给出缓冲，驱动按本 TU 的档位核对与清零。
 * 入参 DDICONTENTPROTECTIONCAPS [SDK: um/d3dumddi.h] 是两个 GUID，两个档
 * 都是 32 字节。 */
static const unsigned CONTENT_PROTECTION_CAPS_X86_SIZE = 36;
static const unsigned CONTENT_PROTECTION_CAPS_X64_SIZE = 40;
static const unsigned CONTENT_PROTECTION_CAPS_X86_PROTECTED_MEMORY_OFFSET = 28;
static const unsigned CONTENT_PROTECTION_CAPS_X64_PROTECTED_MEMORY_OFFSET = 32;

/* 本 TU 的档位：指针 4 字节为 32 位档。 */
static const unsigned CONTENT_PROTECTION_CAPS_SIZE =
   sizeof(void *) == 4 ? CONTENT_PROTECTION_CAPS_X86_SIZE
                       : CONTENT_PROTECTION_CAPS_X64_SIZE;
static const unsigned CONTENT_PROTECTION_CAPS_PROTECTED_MEMORY_OFFSET =
   sizeof(void *) == 4 ? CONTENT_PROTECTION_CAPS_X86_PROTECTED_MEMORY_OFFSET
                       : CONTENT_PROTECTION_CAPS_X64_PROTECTED_MEMORY_OFFSET;
static const unsigned CONTENT_PROTECTION_INFO_SIZE = 32;

/* 类型 43 的出参是一个 UINT [SDK: um/d3dumddi.h 的 D3DDDICAPS_GETCERTIFICATESIZE]。 */
static const unsigned CERTIFICATE_SIZE_BYTES = 4;

enum ContentProtectionCapsCheck {
   CP_CAPS_OK = 0,
   CP_CAPS_NO_DATA,     /* pData 为空 */
   CP_CAPS_TOO_SMALL,   /* DataSize 小于结构大小 */
};

inline ContentProtectionCapsCheck
ContentProtectionCapsCheckOf(const void *pData, unsigned data_size)
{
   if (!pData)
      return CP_CAPS_NO_DATA;
   if (data_size < CONTENT_PROTECTION_CAPS_SIZE)
      return CP_CAPS_TOO_SMALL;
   return CP_CAPS_OK;
}

/* 回答类型 42 时只清本档的 sizeof 字节（64 位档 40、32 位档 36）：运行时
 * 给的缓冲可能比结构大，超出的部分不归本结构。 */
inline void
ContentProtectionCapsClear(void *pData)
{
   memset(pData, 0, CONTENT_PROTECTION_CAPS_SIZE);
}

/* ------------------------------------------------------------------ */
/* 2. 类型 43 的写 0 判定                                              */
/* ------------------------------------------------------------------ */

inline bool
CertificateSizeWritable(const void *pData, unsigned data_size)
{
   return pData && data_size >= CERTIFICATE_SIZE_BYTES;
}

/* ------------------------------------------------------------------ */
/* 3. GUID 与类型名字                                                  */
/* ------------------------------------------------------------------ */

/* 完整 GUID 的文本长度：{XXXXXXXX-XXXX-XXXX-XXXX-XXXXXXXXXXXX} 38 个字符
 * 加结尾的 0。 */
static const unsigned GUID_TEXT_SIZE = 39;

/* 16 字节小端 GUID 写成完整的 {…} 串；指针为空时写全 0 的串。空指针在
 * 类型 42～44 的入参里表示"没有给出加密类型或证书条件"，日志照全 0 记，不拒绝。 */
inline void
GuidText(const uint8_t *guid_le, char *buf)
{
   if (!guid_le) {
      snprintf(buf, GUID_TEXT_SIZE,
               "{00000000-0000-0000-0000-000000000000}");
      return;
   }
   snprintf(buf, GUID_TEXT_SIZE,
            "{%08X-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X}",
            (unsigned)guid_le[0] | ((unsigned)guid_le[1] << 8) |
               ((unsigned)guid_le[2] << 16) | ((unsigned)guid_le[3] << 24),
            (unsigned)guid_le[4] | ((unsigned)guid_le[5] << 8),
            (unsigned)guid_le[6] | ((unsigned)guid_le[7] << 8),
            guid_le[8], guid_le[9], guid_le[10], guid_le[11], guid_le[12],
            guid_le[13], guid_le[14], guid_le[15]);
}

/* DDIAUTHENTICATEDCHANNELTYPE [SDK: um/d3dumddi.h] 只有 2（driver software）
 * 与 3（driver hardware）两个值；0、1（应用侧的 D3DAUTHENTICATEDCHANNEL_D3D9
 * 由运行时自己实现，不进驱动）与其余值都记 unknown。 */
inline const char *
ChannelTypeName(unsigned type)
{
   switch (type) {
   case 2:
      return "DRIVER_SOFTWARE";
   case 3:
      return "DRIVER_HARDWARE";
   default:
      return "unknown";
   }
}

/* D3DDDI_CERTIFICATETYPE [SDK: um/d3dumddi.h] 只有 1（认证通道）与
 * 2（加密会话）两个值。 */
inline const char *
CertificateTypeName(unsigned type)
{
   switch (type) {
   case 1:
      return "AUTHENTICATED_CHANNEL";
   case 2:
      return "CRYPTOSESSION";
   default:
      return "unknown";
   }
}

/* ------------------------------------------------------------------ */
/* 4. 十三个入口的名字与原因串                                          */
/* ------------------------------------------------------------------ */

enum CryptoEntry {
   CRYPTO_CREATE_AUTHENTICATED_CHANNEL = 0,
   CRYPTO_AUTHENTICATED_CHANNEL_KEY_EXCHANGE,
   CRYPTO_QUERY_AUTHENTICATED_CHANNEL,
   CRYPTO_CONFIGURE_AUTHENTICATED_CHANNEL,
   CRYPTO_DESTROY_AUTHENTICATED_CHANNEL,
   CRYPTO_CREATE_CRYPTO_SESSION,
   CRYPTO_CRYPTO_SESSION_KEY_EXCHANGE,
   CRYPTO_DESTROY_CRYPTO_SESSION,
   CRYPTO_ENCRYPTION_BLT,
   CRYPTO_START_SESSION_KEY_REFRESH,
   CRYPTO_FINISH_SESSION_KEY_REFRESH,
   CRYPTO_GET_ENCRYPTION_BLT_KEY,
   CRYPTO_DECRYPTION_BLT,
   CRYPTO_ENTRY_COUNT,
};

struct CryptoEntryText {
   const char *name;    /* DDI 名，不带 D3D9 前缀 */
   const char *reason;  /* 拒绝的原因，日志行的后半段 */
};

/* 原因串是最终结论：本驱动不做硬件内容保护（安全内存、HDCP 与 PlayReady
 * 三项不实施），所以无法创建认证通道与加密会话；作用在这两类对象上的入口
 * 也就没有对象可用。 */
static const CryptoEntryText CRYPTO_ENTRY_TEXTS[CRYPTO_ENTRY_COUNT] = {
   { "CreateAuthenticatedChannel", "no hardware content protection" },
   { "AuthenticatedChannelKeyExchange",
     "no crypto session or authenticated channel exists" },
   { "QueryAuthenticatedChannel",
     "no crypto session or authenticated channel exists" },
   { "ConfigureAuthenticatedChannel",
     "no crypto session or authenticated channel exists" },
   { "DestroyAuthenticatedChannel",
     "no crypto session or authenticated channel exists" },
   { "CreateCryptoSession", "no hardware content protection" },
   { "CryptoSessionKeyExchange",
     "no crypto session or authenticated channel exists" },
   { "DestroyCryptoSession",
     "no crypto session or authenticated channel exists" },
   { "EncryptionBlt", "no crypto session or authenticated channel exists" },
   { "StartSessionKeyRefresh",
     "no crypto session or authenticated channel exists" },
   { "FinishSessionKeyRefresh",
     "no crypto session or authenticated channel exists" },
   { "GetEncryptionBltKey",
     "no crypto session or authenticated channel exists" },
   { "DecryptionBlt", "no crypto session or authenticated channel exists" },
};

inline bool
CryptoEntryValid(unsigned entry)
{
   return entry < CRYPTO_ENTRY_COUNT;
}

inline const char *
CryptoEntryName(unsigned entry)
{
   return CryptoEntryValid(entry) ? CRYPTO_ENTRY_TEXTS[entry].name : "unknown";
}

inline const char *
CryptoEntryReason(unsigned entry)
{
   return CryptoEntryValid(entry) ? CRYPTO_ENTRY_TEXTS[entry].reason
                                  : "no hardware content protection";
}

} /* namespace d3d10umd_d9crypto */

#endif /* D3D10UMD_D3D9_CRYPTO_H */
