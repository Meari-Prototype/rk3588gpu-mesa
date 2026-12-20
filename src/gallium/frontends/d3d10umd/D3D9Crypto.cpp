/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D9Crypto.cpp --
 *    D3D9 用户态驱动的内容保护：类型 42～44 的系统一侧与十三个入口的实现。
 *    本驱动没有任何硬件内容保护（安全内存、HDCP 与 PlayReady 三项不实施），
 *    因此能力查询如实回答"没有"，建认证通道与加密会话失败，作用在这两类
 *    对象上的入口也失败；每个拒绝写一行带入口名、对象、字段与取值的原因
 *    （同一原因只写第一次，之后只计数）。
 *    判定与文本在 D3D9Crypto.h（不引 WDK 头）；本文件只做系统一侧的日志与
 *    出参处理。类型 42～44 由 D3D9Adapter.cpp 的 D3D9GetCaps 转调这里的三个
 *    查询，十三个入口由 D3D9State.cpp 按处置表接进函数表。
 *    D3DDDIERR_UNSUPPORTEDCRYPTO 是 D3D9 的 CreateCryptoSession 页列出的
 *    "加密类型不受支持"的返回码；建认证通道与其余入口的页没有"不支持"一类
 *    的码，保持 E_NOTIMPL。
 * 文档：DSP-PROT-UCAPS
 */

#include "D3D9Private.h"
#include "D3D9Crypto.h"

#include <stddef.h>

using namespace d3d10umd_d9crypto;

/* 写死的结构常量对 SDK 头核对（做法同 D3D9Adapter.cpp 对 DXVA 结构的断言）。
 * 大小与 ProtectedMemorySize 的偏移按本 TU 的档位取 D3D9Crypto.h 的常量：
 * 64 位档为 40 与 32，32 位档为 36 与 28。 */
static_assert(sizeof(D3DCONTENTPROTECTIONCAPS) == CONTENT_PROTECTION_CAPS_SIZE,
              "D3DCONTENTPROTECTIONCAPS size drift");
static_assert(offsetof(D3DCONTENTPROTECTIONCAPS, ProtectedMemorySize) ==
                 CONTENT_PROTECTION_CAPS_PROTECTED_MEMORY_OFFSET,
              "D3DCONTENTPROTECTIONCAPS ProtectedMemorySize offset drift");
static_assert(sizeof(DDICONTENTPROTECTIONCAPS) == CONTENT_PROTECTION_INFO_SIZE,
              "DDICONTENTPROTECTIONCAPS size drift");
static_assert(sizeof(((D3DDDIARG_CREATECRYPTOSESSION *)0)->CryptoType) ==
                 sizeof(GUID),
              "D3DDDIARG_CREATECRYPTOSESSION CryptoType drift");

/* 记一次后计数：第一次（返回 true）由调用方写全文，之后只计数，
 * 与 D3D9FuncTable.h 的 NotImplSlot
 * 同一套口径；D3D9 的 DDI 在运行时的应用线程上进来，竞争最多丢计数。 */
struct CryptoLogSlot {
   volatile LONG logged;
   volatile LONG count;
};

static bool
CryptoLogHit(CryptoLogSlot *slot)
{
   InterlockedIncrement(&slot->count);
   return InterlockedCompareExchange(&slot->logged, 1, 0) == 0;
}

/* 类型 42 的三个原因（回答、出参为空、出参太小）与类型 43、44 各一个；
 * 十三个入口各两个（入参为空、主原因）。 */
static CryptoLogSlot g_caps42_log[3];
static CryptoLogSlot g_caps43_log;
static CryptoLogSlot g_caps44_log;
static CryptoLogSlot g_entry_log[CRYPTO_ENTRY_COUNT][2];

/* 十三个入口的拒绝行。 */
static void
CryptoReject(unsigned entry)
{
   if (!CryptoLogHit(&g_entry_log[entry][1]))
      return;
   D3D9Warnf("%s REJECT %s\n", CryptoEntryName(entry),
             CryptoEntryReason(entry));
}

/* 入参结构为空：所有入口按参数无效处理，写一行原因。 */
static HRESULT
CryptoNullArgs(unsigned entry)
{
   if (CryptoLogHit(&g_entry_log[entry][0]))
      D3D9Warnf("%s REJECT data is NULL -> E_INVALIDARG\n",
                CryptoEntryName(entry));
   return E_INVALIDARG;
}

/* 类型 43、44 的入参 DDICERTIFICATEINFO 写明三个字段；pInfo 为空时三个
 * 字段都记 none（入参只用于日志，不拒绝）。 */
static void
CertificateInfoText(const DDICERTIFICATEINFO *info, char *buf, unsigned cap)
{
   char crypto[GUID_TEXT_SIZE];

   if (!info) {
      snprintf(buf, cap, "cert-type=none channel=none crypto=none");
      return;
   }
   GuidText((const uint8_t *)&info->CryptoSessionType, crypto);
   snprintf(buf, cap, "cert-type=%s(%u) channel=%s(%u) crypto=%s",
            CertificateTypeName((unsigned)info->CertificateType),
            (unsigned)info->CertificateType,
            ChannelTypeName((unsigned)info->ChannelType),
            (unsigned)info->ChannelType, crypto);
}

/* 类型 42：能力查询。出参为空或小于 D3DCONTENTPROTECTIONCAPS 时按参数无效
 * 拒绝；否则按本档的 sizeof 字节清零（64 位档 40、32 位档 36）、返回 S_OK。
 * 第一次回答写一行全部字段为 0 的结论，入参的两个 GUID 与缓冲大小一起写出。 */
HRESULT
D3D9ContentProtectionCapsQuery(const D3DDDIARG_GETCAPS *data)
{
   const DDICONTENTPROTECTIONCAPS *info =
      (const DDICONTENTPROTECTIONCAPS *)data->pInfo;
   char crypto[GUID_TEXT_SIZE];
   char profile[GUID_TEXT_SIZE];

   GuidText(info ? (const uint8_t *)&info->CryptoType : NULL, crypto);
   GuidText(info ? (const uint8_t *)&info->DecodeProfile : NULL, profile);

   switch (ContentProtectionCapsCheckOf(data->pData, data->DataSize)) {
   case CP_CAPS_NO_DATA:
      if (CryptoLogHit(&g_caps42_log[1]))
         D3D9Warnf("GetCaps: type=42 (GETCONTENTPROTECTIONCAPS) REJECT pData is NULL "
                   "size=%u want %u crypto=%s profile=%s -> E_INVALIDARG\n",
                   data->DataSize, CONTENT_PROTECTION_CAPS_SIZE, crypto, profile);
      return E_INVALIDARG;
   case CP_CAPS_TOO_SMALL:
      if (CryptoLogHit(&g_caps42_log[2]))
         D3D9Warnf("GetCaps: type=42 (GETCONTENTPROTECTIONCAPS) REJECT DataSize=%u "
                   "want %u crypto=%s profile=%s -> E_INVALIDARG\n",
                   data->DataSize, CONTENT_PROTECTION_CAPS_SIZE, crypto, profile);
      return E_INVALIDARG;
   case CP_CAPS_OK:
      break;
   }

   ContentProtectionCapsClear(data->pData);
   if (CryptoLogHit(&g_caps42_log[0]))
      D3D9Warnf("GetCaps: type=42 (GETCONTENTPROTECTIONCAPS) answered no content "
                "protection: Caps=0 KeyExchangeType=GUID_NULL "
                "BufferAlignmentStart=0 BlockAlignmentSize=0 "
                "ProtectedMemorySize=0 crypto=%s profile=%s size=%u\n",
                crypto, profile, data->DataSize);
   return S_OK;
}

/* 类型 43：证书大小。没有证书可给，出参在大小足够时写 0，返回 E_NOTIMPL。 */
HRESULT
D3D9CertificateSizeQuery(const D3DDDIARG_GETCAPS *data)
{
   char text[160];

   if (CertificateSizeWritable(data->pData, data->DataSize))
      *(UINT *)data->pData = 0;

   CertificateInfoText((const DDICERTIFICATEINFO *)data->pInfo, text,
                       sizeof(text));
   if (CryptoLogHit(&g_caps43_log))
      D3D9Warnf("GetCaps: type=43 (GETCERTIFICATESIZE) REJECT no certificate: "
                "no content protection %s size=%u -> E_NOTIMPL\n",
                text, data->DataSize);
   return E_NOTIMPL;
}

/* 类型 44：证书本身。没有证书可给，不写出参，返回 E_NOTIMPL。 */
HRESULT
D3D9CertificateQuery(const D3DDDIARG_GETCAPS *data)
{
   char text[160];

   CertificateInfoText((const DDICERTIFICATEINFO *)data->pInfo, text,
                       sizeof(text));
   if (CryptoLogHit(&g_caps44_log))
      D3D9Warnf("GetCaps: type=44 (GETCERTIFICATE) REJECT no certificate: "
                "no content protection %s size=%u -> E_NOTIMPL\n",
                text, data->DataSize);
   return E_NOTIMPL;
}

/* ------------------------------------------------------------------ */
/* 十三个入口                                                          */
/* ------------------------------------------------------------------ */

/* 建认证通道：句柄清为 NULL 后拒绝。通道类型照 DDIAUTHENTICATEDCHANNELTYPE
 * 的名字写值。 */
HRESULT APIENTRY
D3D9CreateAuthenticatedChannel(HANDLE hDevice,
                               D3DDDIARG_CREATEAUTHENTICATEDCHANNEL *data)
{
   (void)hDevice;

   if (!data)
      return CryptoNullArgs(CRYPTO_CREATE_AUTHENTICATED_CHANNEL);

   data->hChannel = NULL;
   if (CryptoLogHit(&g_entry_log[CRYPTO_CREATE_AUTHENTICATED_CHANNEL][1]))
      D3D9Warnf("CreateAuthenticatedChannel REJECT channel=%s(%u): "
                "no hardware content protection -> E_NOTIMPL\n",
                ChannelTypeName((unsigned)data->ChannelType),
                (unsigned)data->ChannelType);
   return E_NOTIMPL;
}

/* 建加密会话：句柄清为 NULL 后拒绝。加密类型与解码 profile 是两个 GUID，
 * 返回码是 D3D9 的 CreateCryptoSession 页列出的 D3DDDIERR_UNSUPPORTEDCRYPTO
 * （加密类型不受支持）。 */
HRESULT APIENTRY
D3D9CreateCryptoSession(HANDLE hDevice, D3DDDIARG_CREATECRYPTOSESSION *data)
{
   char crypto[GUID_TEXT_SIZE];
   char profile[GUID_TEXT_SIZE];

   (void)hDevice;

   if (!data)
      return CryptoNullArgs(CRYPTO_CREATE_CRYPTO_SESSION);

   data->hCryptoSession = NULL;
   GuidText((const uint8_t *)&data->CryptoType, crypto);
   GuidText((const uint8_t *)&data->DecodeProfile, profile);
   if (CryptoLogHit(&g_entry_log[CRYPTO_CREATE_CRYPTO_SESSION][1]))
      D3D9Warnf("CreateCryptoSession REJECT crypto=%s profile=%s: "
                "no hardware content protection -> 0x%08lx\n",
                crypto, profile, (unsigned long)D3DDDIERR_UNSUPPORTEDCRYPTO);
   return D3DDDIERR_UNSUPPORTEDCRYPTO;
}

/* 通道的密钥交换。不读入参里的句柄内容：本驱动无法创建通道，句柄不可能有效。 */
HRESULT APIENTRY
D3D9AuthenticatedChannelKeyExchange(
   HANDLE hDevice, D3DDDIARG_AUTHENTICATEDCHANNELKEYEXCHANGE *data)
{
   (void)hDevice;

   if (!data)
      return CryptoNullArgs(CRYPTO_AUTHENTICATED_CHANNEL_KEY_EXCHANGE);
   CryptoReject(CRYPTO_AUTHENTICATED_CHANNEL_KEY_EXCHANGE);
   return E_NOTIMPL;
}

/* 通道查询。原型没有大小字段的入参以外，出参缓冲与大小都有效时清零后
 * 拒绝：应用拿到的是一块全 0 的应答，不是运行时的原值。 */
HRESULT APIENTRY
D3D9QueryAuthenticatedChannel(HANDLE hDevice,
                              CONST D3DDDIARG_QUERYAUTHENTICATEDCHANNEL *data)
{
   (void)hDevice;

   if (!data)
      return CryptoNullArgs(CRYPTO_QUERY_AUTHENTICATED_CHANNEL);

   if (data->pOutputData && data->OutputSize)
      memset(data->pOutputData, 0, data->OutputSize);
   CryptoReject(CRYPTO_QUERY_AUTHENTICATED_CHANNEL);
   return E_NOTIMPL;
}

/* 通道配置。结构只有输出指针、没有输出大小，无法核对，出参不动。 */
HRESULT APIENTRY
D3D9ConfigureAuthenticatedChannel(
   HANDLE hDevice, CONST D3DDDIARG_CONFIGUREAUTHENTICATEDCHANNEL *data)
{
   (void)hDevice;

   if (!data)
      return CryptoNullArgs(CRYPTO_CONFIGURE_AUTHENTICATED_CHANNEL);
   CryptoReject(CRYPTO_CONFIGURE_AUTHENTICATED_CHANNEL);
   return E_NOTIMPL;
}

HRESULT APIENTRY
D3D9DestroyAuthenticatedChannel(
   HANDLE hDevice, CONST D3DDDIARG_DESTROYAUTHENTICATEDCHANNEL *data)
{
   (void)hDevice;

   if (!data)
      return CryptoNullArgs(CRYPTO_DESTROY_AUTHENTICATED_CHANNEL);
   CryptoReject(CRYPTO_DESTROY_AUTHENTICATED_CHANNEL);
   return E_NOTIMPL;
}

HRESULT APIENTRY
D3D9CryptoSessionKeyExchange(HANDLE hDevice,
                             D3DDDIARG_CRYPTOSESSIONKEYEXCHANGE *data)
{
   (void)hDevice;

   if (!data)
      return CryptoNullArgs(CRYPTO_CRYPTO_SESSION_KEY_EXCHANGE);
   CryptoReject(CRYPTO_CRYPTO_SESSION_KEY_EXCHANGE);
   return E_NOTIMPL;
}

HRESULT APIENTRY
D3D9DestroyCryptoSession(HANDLE hDevice,
                         CONST D3DDDIARG_DESTROYCRYPTOSESSION *data)
{
   (void)hDevice;

   if (!data)
      return CryptoNullArgs(CRYPTO_DESTROY_CRYPTO_SESSION);
   CryptoReject(CRYPTO_DESTROY_CRYPTO_SESSION);
   return E_NOTIMPL;
}

/* 加密回读。pIV 是出参（回读用的初始向量），结构里没有它的大小，无法
 * 核对，出参不动。 */
HRESULT APIENTRY
D3D9EncryptionBlt(HANDLE hDevice, CONST D3DDDIARG_ENCRYPTIONBLT *data)
{
   (void)hDevice;

   if (!data)
      return CryptoNullArgs(CRYPTO_ENCRYPTION_BLT);
   CryptoReject(CRYPTO_ENCRYPTION_BLT);
   return E_NOTIMPL;
}

/* 开始会话密钥刷新。随机数缓冲与大小都有效时清零后拒绝。 */
HRESULT APIENTRY
D3D9StartSessionKeyRefresh(HANDLE hDevice,
                           CONST D3DDDIARG_STARTSESSIONKEYREFRESH *data)
{
   (void)hDevice;

   if (!data)
      return CryptoNullArgs(CRYPTO_START_SESSION_KEY_REFRESH);

   if (data->pRandomNumber && data->RandomNumberSize)
      memset(data->pRandomNumber, 0, data->RandomNumberSize);
   CryptoReject(CRYPTO_START_SESSION_KEY_REFRESH);
   return E_NOTIMPL;
}

HRESULT APIENTRY
D3D9FinishSessionKeyRefresh(HANDLE hDevice,
                            CONST D3DDDIARG_FINISHSESSIONKEYREFRESH *data)
{
   (void)hDevice;

   if (!data)
      return CryptoNullArgs(CRYPTO_FINISH_SESSION_KEY_REFRESH);
   CryptoReject(CRYPTO_FINISH_SESSION_KEY_REFRESH);
   return E_NOTIMPL;
}

/* 取加密回读的密钥。回读密钥缓冲与大小都有效时清零后拒绝。 */
HRESULT APIENTRY
D3D9GetEncryptionBltKey(HANDLE hDevice,
                        CONST D3DDDIARG_GETENCRYPTIONBLTKEY *data)
{
   (void)hDevice;

   if (!data)
      return CryptoNullArgs(CRYPTO_GET_ENCRYPTION_BLT_KEY);

   if (data->pReadBackKey && data->KeySize)
      memset(data->pReadBackKey, 0, data->KeySize);
   CryptoReject(CRYPTO_GET_ENCRYPTION_BLT_KEY);
   return E_NOTIMPL;
}

HRESULT APIENTRY
D3D9DecryptionBlt(HANDLE hDevice, CONST D3DDDIARG_DECRYPTIONBLT *data)
{
   (void)hDevice;

   if (!data)
      return CryptoNullArgs(CRYPTO_DECRYPTION_BLT);
   CryptoReject(CRYPTO_DECRYPTION_BLT);
   return E_NOTIMPL;
}
