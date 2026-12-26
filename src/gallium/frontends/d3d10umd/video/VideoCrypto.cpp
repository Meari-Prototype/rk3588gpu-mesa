/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * VideoCrypto.cpp --
 *    D3D11 视频的加密会话与认证通道入口（VID-D11V-CRYPT）。
 *
 *    本驱动没有硬件内容保护，视频接口如实报告没有保护能力：
 *      · GetContentProtectionCaps 返回 S_OK、能力结构全 0
 *        （Caps、KeyExchangeTypeCount、BlockAlignmentSize、ProtectedMemorySize）。
 *      · GetCryptoKeyExchangeType 的下标恒越界（KeyExchangeTypeCount = 0）回
 *        E_INVALIDARG，不写出 pKeyExchangeType。
 *      · CreateCryptoSession 返回 D3DDDIERR_UNSUPPORTEDCRYPTO（DDI 页把它列为
 *        "给定的加密类型不受解码 profile 支持"的返回码），
 *        CreateAuthenticatedChannel 返回 E_NOTIMPL；两者都写原因（入口名、调用方
 *        给的类型：加密会话给 CryptoType GUID、认证通道给 ChannelType 读数）。
 *        运行时把返回值原样交给应用。
 *      · CalcPrivateCryptoSessionSize、CalcPrivateAuthenticatedChannelSize 回
 *        最小大小（一个指针宽；创建入口永不成功，这块私有区不会被用到）。
 *      · 其余入口都作用在无法创建的加密会话 / 认证通道对象上：只写原因、不调
 *        pfnSetErrorCb（pfnSetErrorCb 本身为空也要能跑），返回 HRESULT 的回
 *        E_NOTIMPL，写出参数的先清零再回，不向运行时交它不认的错误码。
 *
 *    原型逐参数抄自 WDK 头 d3d10umddi.h 的加密与认证通道 typedef；同名同型的槽
 *    在五版表共用一份实现，NegotiateCryptoSessionKeyExchange 在 2.4 表换了签名、
 *    2.4 另加 MT 项，按签名各一份（MT 与非 MT 名字分开，日志能说清是哪个槽）。
 *
 *    这些入口没有跨调用的状态，也不读设备上的能力计划，所以不从 VideoDevice 取
 *    任何字段；调用频率用每入口一个 static 计数限频（同一原因第一次全写、之后
 *    按 d3d10umd_log_slot 采样）。程序输出用英文。
 * 文档：VID-D11V-CRYPT
 */

#include "State.h"
#include "Debug.h"
#include "Video.h"

#include <stdio.h>
#include <string.h>

namespace {

/* GUID 写成标准字符串（{XXXXXXXX-XXXX-XXXX-XXXX-XXXXXXXXXXXX}）；NULL 按全 0
 * 的 GUID 记，避免出参为空时打印出未初始化字节。 */
void
GuidText(CONST GUID *g, char *buf, unsigned n)
{
   if (NULL == g) {
      snprintf(buf, n, "%s", "{00000000-0000-0000-0000-000000000000}");
      return;
   }
   snprintf(buf, n,
            "{%08lX-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X}",
            (unsigned long) g->Data1,
            (unsigned) g->Data2, (unsigned) g->Data3,
            (unsigned) g->Data4[0], (unsigned) g->Data4[1],
            (unsigned) g->Data4[2], (unsigned) g->Data4[3],
            (unsigned) g->Data4[4], (unsigned) g->Data4[5],
            (unsigned) g->Data4[6], (unsigned) g->Data4[7]);
}

/* 作用在无法创建的对象上的入口共用的原因行：限频口径同 VideoFuncs.cpp 的占位
 * （每个展开点自带一个 static 计数）。 */
#define CRYPT_NO_OBJECT(ENTRY)                                             \
    do {                                                                   \
        static unsigned crypt_reject_cnt_ = 0;                             \
        if (d3d10umd_log_slot(&crypt_reject_cnt_)) {                        \
            DebugPrintf("video: %s REJECT no crypto session or "           \
                        "authenticated channel exists (no hardware content "\
                        "protection)\n", ENTRY);                           \
        }                                                                  \
    } while (0)

/* 出参指针为空的入参错误（与"作用在无法创建的对象上"是两类原因，各写各的）。 */
#define CRYPT_BAD_POINTER(ENTRY, FIELD)                                    \
    do {                                                                   \
        static unsigned crypt_null_cnt_ = 0;                               \
        if (d3d10umd_log_slot(&crypt_null_cnt_)) {                          \
            DebugPrintf("video: %s REJECT field=%s value=NULL\n",           \
                        ENTRY, FIELD);                                     \
        }                                                                  \
    } while (0)

} /* anonymous namespace */


/* ---- 内容保护能力与密钥交换类型 ---- */

HRESULT APIENTRY
VideoCryptoGetContentProtectionCaps(D3D10DDI_HDEVICE hDevice,
                                    CONST GUID *pCryptoType,
                                    CONST GUID *pDecodeProfile,
                                    D3D11_1DDI_VIDEO_CONTENT_PROTECTION_CAPS *pCaps)
{
   char crypto[64];
   char profile[64];
   static unsigned report_cnt = 0;

   (void) hDevice;
   LOG_ENTRYPOINT();

   if (NULL == pCaps) {
      CRYPT_BAD_POINTER("GetContentProtectionCaps", "pCaps");
      return E_INVALIDARG;
   }

   /* 报无保护能力：四个字段全 0。 */
   memset(pCaps, 0, sizeof *pCaps);

   GuidText(pCryptoType, crypto, sizeof crypto);
   GuidText(pDecodeProfile, profile, sizeof profile);
   if (d3d10umd_log_slot(&report_cnt)) {
      DebugPrintf("video: GetContentProtectionCaps report no content protection "
                  "(no hardware content protection; caps=0 "
                  "key-exchange-type-count=0 protected-memory-size=0) "
                  "crypto=%s profile=%s\n",
                  crypto, profile);
   }
   return S_OK;
}

HRESULT APIENTRY
VideoCryptoGetCryptoKeyExchangeType(D3D10DDI_HDEVICE hDevice,
                                    CONST GUID *pCryptoType,
                                    CONST GUID *pDecodeProfile,
                                    UINT Index, GUID *pKeyExchangeType)
{
   char crypto[64];
   char profile[64];
   static unsigned reject_cnt = 0;

   (void) hDevice;
   LOG_ENTRYPOINT();

   if (NULL == pKeyExchangeType) {
      CRYPT_BAD_POINTER("GetCryptoKeyExchangeType", "pKeyExchangeType");
      return E_INVALIDARG;
   }

   /* KeyExchangeTypeCount 报 0，任何下标都越界；越界不写出半截 GUID。 */
   GuidText(pCryptoType, crypto, sizeof crypto);
   GuidText(pDecodeProfile, profile, sizeof profile);
   if (d3d10umd_log_slot(&reject_cnt)) {
      DebugPrintf("video: GetCryptoKeyExchangeType REJECT index=%u "
                  "out-of-range (KeyExchangeTypeCount=0) crypto=%s profile=%s\n",
                  Index, crypto, profile);
   }
   return E_INVALIDARG;
}


/* ---- 加密会话：私有大小、建与拆 ---- */

SIZE_T APIENTRY
VideoCryptoCalcPrivateCryptoSessionSize(D3D10DDI_HDEVICE hDevice,
                                        CONST D3D11_1DDIARG_CREATECRYPTOSESSION *pCreateData)
{
   static unsigned cnt = 0;

   (void) hDevice;
   (void) pCreateData;
   LOG_ENTRYPOINT();

   if (d3d10umd_log_slot(&cnt)) {
      DebugPrintf("video: CalcPrivateCryptoSessionSize minimum %u "
                  "(CreateCryptoSession never succeeds)\n",
                  (unsigned) sizeof(void *));
   }
   return sizeof(void *);
}

HRESULT APIENTRY
VideoCryptoCreateCryptoSession(D3D10DDI_HDEVICE hDevice,
                               CONST D3D11_1DDIARG_CREATECRYPTOSESSION *pCreateData,
                               D3D11_1DDI_HCRYPTOSESSION hCryptoSession,
                               D3D11_1DDI_HRTCRYPTOSESSION hRTCryptoSession)
{
   char crypto[64];
   static unsigned cnt = 0;

   (void) hDevice;
   (void) hCryptoSession;
   (void) hRTCryptoSession;
   LOG_ENTRYPOINT();

   GuidText(pCreateData ? &pCreateData->CryptoType : NULL, crypto, sizeof crypto);
   if (d3d10umd_log_slot(&cnt)) {
      DebugPrintf("video: CreateCryptoSession REJECT "
                  "D3DDDIERR_UNSUPPORTEDCRYPTO crypto-type=%s: "
                  "no hardware content protection\n", crypto);
   }
   return D3DDDIERR_UNSUPPORTEDCRYPTO;
}

VOID APIENTRY
VideoCryptoDestroyCryptoSession(D3D10DDI_HDEVICE hDevice,
                                D3D11_1DDI_HCRYPTOSESSION hCryptoSession)
{
   (void) hDevice;
   (void) hCryptoSession;
   LOG_ENTRYPOINT();
   CRYPT_NO_OBJECT("DestroyCryptoSession");
}

HRESULT APIENTRY
VideoCryptoCryptoSessionGetHandle(D3D10DDI_HDEVICE hDevice,
                                  D3D11_1DDI_HCRYPTOSESSION hCryptoSession,
                                  HANDLE *pHandle)
{
   (void) hDevice;
   (void) hCryptoSession;
   LOG_ENTRYPOINT();

   if (NULL != pHandle)
      *pHandle = NULL;
   CRYPT_NO_OBJECT("CryptoSessionGetHandle");
   return E_NOTIMPL;
}


/* ---- 加密会话上的其余操作（无法创建的对象） ---- */

HRESULT APIENTRY
VideoCryptoNegotiateCryptoSessionKeyExchange(D3D10DDI_HDEVICE hDevice,
                                             D3D11_1DDI_HCRYPTOSESSION hCryptoSession,
                                             UINT DataSize, BYTE *pData)
{
   (void) hDevice;
   (void) hCryptoSession;
   (void) DataSize;
   (void) pData;
   LOG_ENTRYPOINT();
   CRYPT_NO_OBJECT("NegotiateCryptoSessionKeyExchange");
   return E_NOTIMPL;
}

HRESULT APIENTRY
VideoCryptoNegotiateCryptoSessionKeyExchange2_4(D3D10DDI_HDEVICE hDevice,
                                                D3D11_1DDI_HCRYPTOSESSION hCryptoSession,
                                                D3DWDDM2_4DDI_CRYPTO_SESSION_KEY_EXCHANGE_FLAGS flags,
                                                UINT DataSize, BYTE *pData)
{
   (void) hDevice;
   (void) hCryptoSession;
   (void) flags;
   (void) DataSize;
   (void) pData;
   LOG_ENTRYPOINT();
   CRYPT_NO_OBJECT("NegotiateCryptoSessionKeyExchange (2.4)");
   return E_NOTIMPL;
}

HRESULT APIENTRY
VideoCryptoNegotiateCryptoSessionKeyExchangeMT(D3D10DDI_HDEVICE hDevice,
                                               D3D11_1DDI_HCRYPTOSESSION hCryptoSession,
                                               D3DWDDM2_4DDI_CRYPTO_SESSION_KEY_EXCHANGE_FLAGS flags,
                                               UINT DataSize, BYTE *pData)
{
   (void) hDevice;
   (void) hCryptoSession;
   (void) flags;
   (void) DataSize;
   (void) pData;
   LOG_ENTRYPOINT();
   CRYPT_NO_OBJECT("NegotiateCryptoSessionKeyExchangeMT");
   return E_NOTIMPL;
}

VOID APIENTRY
VideoCryptoEncryptionBlt(D3D10DDI_HDEVICE hDevice,
                         D3D11_1DDI_HCRYPTOSESSION hCryptoSession,
                         D3D10DDI_HRESOURCE hSrcResource,
                         D3D10DDI_HRESOURCE hDstResource,
                         UINT IVSize, CONST VOID *pIV)
{
   (void) hDevice;
   (void) hCryptoSession;
   (void) hSrcResource;
   (void) hDstResource;
   (void) IVSize;
   (void) pIV;
   LOG_ENTRYPOINT();
   CRYPT_NO_OBJECT("EncryptionBlt");
}

VOID APIENTRY
VideoCryptoDecryptionBlt(D3D10DDI_HDEVICE hDevice,
                         D3D11_1DDI_HCRYPTOSESSION hCryptoSession,
                         D3D10DDI_HRESOURCE hSrcResource,
                         D3D10DDI_HRESOURCE hDstResource,
                         CONST D3D11_1DDI_ENCRYPTED_BLOCK_INFO *pEncryptedBlockInfo,
                         UINT ContentKeySize, CONST VOID *pContentKey,
                         UINT IVSize, CONST VOID *pIV)
{
   (void) hDevice;
   (void) hCryptoSession;
   (void) hSrcResource;
   (void) hDstResource;
   (void) pEncryptedBlockInfo;
   (void) ContentKeySize;
   (void) pContentKey;
   (void) IVSize;
   (void) pIV;
   LOG_ENTRYPOINT();
   CRYPT_NO_OBJECT("DecryptionBlt");
}

VOID APIENTRY
VideoCryptoStartSessionKeyRefresh(D3D10DDI_HDEVICE hDevice,
                                  D3D11_1DDI_HCRYPTOSESSION hCryptoSession,
                                  UINT RandomNumberSize, VOID *pRandomNumber)
{
   (void) hDevice;
   (void) hCryptoSession;
   (void) RandomNumberSize;
   (void) pRandomNumber;
   LOG_ENTRYPOINT();
   CRYPT_NO_OBJECT("StartSessionKeyRefresh");
}

VOID APIENTRY
VideoCryptoFinishSessionKeyRefresh(D3D10DDI_HDEVICE hDevice,
                                   D3D11_1DDI_HCRYPTOSESSION hCryptoSession)
{
   (void) hDevice;
   (void) hCryptoSession;
   LOG_ENTRYPOINT();
   CRYPT_NO_OBJECT("FinishSessionKeyRefresh");
}

VOID APIENTRY
VideoCryptoGetEncryptionBltKey(D3D10DDI_HDEVICE hDevice,
                               D3D11_1DDI_HCRYPTOSESSION hCryptoSession,
                               UINT KeySize, VOID *pReadbackKey)
{
   (void) hDevice;
   (void) hCryptoSession;
   (void) KeySize;
   (void) pReadbackKey;
   LOG_ENTRYPOINT();
   CRYPT_NO_OBJECT("GetEncryptionBltKey");
}

VOID APIENTRY
VideoCryptoGetCertificateSize(D3D10DDI_HDEVICE hDevice,
                              CONST D3D11_1DDI_CERTIFICATE_INFO *pCertificateInfo,
                              UINT *pCertificateSize)
{
   (void) hDevice;
   (void) pCertificateInfo;
   LOG_ENTRYPOINT();

   if (NULL != pCertificateSize)
      *pCertificateSize = 0;
   CRYPT_NO_OBJECT("GetCertificateSize");
}

VOID APIENTRY
VideoCryptoGetCertificate(D3D10DDI_HDEVICE hDevice,
                          CONST D3D11_1DDI_CERTIFICATE_INFO *pCertificateInfo,
                          UINT CertificateSize, BYTE *pCertificate)
{
   (void) hDevice;
   (void) pCertificateInfo;
   (void) CertificateSize;
   (void) pCertificate;
   LOG_ENTRYPOINT();
   CRYPT_NO_OBJECT("GetCertificate");
}

/* 2.0 加：取新硬件密钥的数据（返回 0）。 */
HRESULT APIENTRY
VideoCryptoGetDataForNewHardwareKey(D3D10DDI_HDEVICE hDevice,
                                    D3D11_1DDI_HCRYPTOSESSION hCryptoSession,
                                    UINT PrivateInputSize,
                                    const void *pPrivatInputData,
                                    UINT64 *pPrivateOutputData)
{
   (void) hDevice;
   (void) hCryptoSession;
   (void) PrivateInputSize;
   (void) pPrivatInputData;
   LOG_ENTRYPOINT();

   if (NULL != pPrivateOutputData)
      *pPrivateOutputData = 0;
   CRYPT_NO_OBJECT("GetDataForNewHardwareKey");
   return E_NOTIMPL;
}

/* 2.0 加：查加密会话状态（无法创建的会话没有密钥可丢，返回 OK，只写原因）。 */
VOID APIENTRY
VideoCryptoCheckCryptoSessionStatus(D3D10DDI_HDEVICE hDevice,
                                    D3D11_1DDI_HCRYPTOSESSION hCryptoSession,
                                    D3DWDDM2_0DDI_CRYPTO_SESSION_STATUS *pStatus)
{
   (void) hDevice;
   (void) hCryptoSession;
   LOG_ENTRYPOINT();

   if (NULL != pStatus)
      *pStatus = D3DWDDM2_0DDI_CRYPTO_SESSION_STATUS_OK;
   CRYPT_NO_OBJECT("CheckCryptoSessionStatus");
}

/* 2.0 加：加密会话私有数据大小（两个出参都返回 0）。 */
VOID APIENTRY
VideoCryptoGetCryptoSessionPrivateDataSize(D3D10DDI_HDEVICE hDevice,
                                           CONST GUID *pCryptoType,
                                           CONST GUID *pDecoderProfile,
                                           CONST GUID *pKeyExchangeType,
                                           UINT *pPrivateInputSize,
                                           UINT *pPrivateOutputSize)
{
   (void) hDevice;
   (void) pCryptoType;
   (void) pDecoderProfile;
   (void) pKeyExchangeType;
   LOG_ENTRYPOINT();

   if (NULL != pPrivateInputSize)
      *pPrivateInputSize = 0;
   if (NULL != pPrivateOutputSize)
      *pPrivateOutputSize = 0;
   CRYPT_NO_OBJECT("GetCryptoSessionPrivateDataSize");
}

VOID APIENTRY
VideoCryptoGetCaptureHandle(D3D10DDI_HDEVICE hDevice,
                            D3D11_1DDI_GETCAPTUREHANDLEDATA *pHandleData)
{
   (void) hDevice;
   LOG_ENTRYPOINT();

   if (NULL != pHandleData) {
      pHandleData->hAllocation = 0;
      pHandleData->DataOffset = 0;
      pHandleData->DataSize = 0;
   }
   CRYPT_NO_OBJECT("GetCaptureHandle");
}


/* ---- 认证通道：私有大小、建与拆、其余操作 ---- */

SIZE_T APIENTRY
VideoCryptoCalcPrivateAuthenticatedChannelSize(D3D10DDI_HDEVICE hDevice,
                                               CONST D3D11_1DDIARG_CREATEAUTHENTICATEDCHANNEL *pCreateData)
{
   static unsigned cnt = 0;

   (void) hDevice;
   (void) pCreateData;
   LOG_ENTRYPOINT();

   if (d3d10umd_log_slot(&cnt)) {
      DebugPrintf("video: CalcPrivateAuthenticatedChannelSize minimum %u "
                  "(CreateAuthenticatedChannel never succeeds)\n",
                  (unsigned) sizeof(void *));
   }
   return sizeof(void *);
}

HRESULT APIENTRY
VideoCryptoCreateAuthenticatedChannel(D3D10DDI_HDEVICE hDevice,
                                      D3D11_1DDIARG_CREATEAUTHENTICATEDCHANNEL *pCreateData,
                                      D3D11_1DDI_HAUTHCHANNEL hAuthChannel,
                                      D3D11_1DDI_HRTAUTHCHANNEL hRTAuthChannel)
{
   static unsigned cnt = 0;

   (void) hDevice;
   (void) hAuthChannel;
   (void) hRTAuthChannel;
   LOG_ENTRYPOINT();

   if (d3d10umd_log_slot(&cnt)) {
      DebugPrintf("video: CreateAuthenticatedChannel REJECT "
                  "channel-type=%u: no hardware content protection\n",
                  pCreateData ? (unsigned) pCreateData->ChannelType : 0u);
   }
   return E_NOTIMPL;
}

VOID APIENTRY
VideoCryptoDestroyAuthenticatedChannel(D3D10DDI_HDEVICE hDevice,
                                       D3D11_1DDI_HAUTHCHANNEL hAuthChannel)
{
   (void) hDevice;
   (void) hAuthChannel;
   LOG_ENTRYPOINT();
   CRYPT_NO_OBJECT("DestroyAuthenticatedChannel");
}

HRESULT APIENTRY
VideoCryptoNegotiateAuthenticatedChannelKeyExchange(D3D10DDI_HDEVICE hDevice,
                                                    D3D11_1DDI_HAUTHCHANNEL hCAuthChannel,
                                                    UINT DataSize, VOID *pData)
{
   (void) hDevice;
   (void) hCAuthChannel;
   (void) DataSize;
   (void) pData;
   LOG_ENTRYPOINT();
   CRYPT_NO_OBJECT("NegotiateAuthenticatedChannelKeyExchange");
   return E_NOTIMPL;
}

HRESULT APIENTRY
VideoCryptoQueryAuthenticatedChannel(D3D10DDI_HDEVICE hDevice,
                                     D3D11_1DDI_HAUTHCHANNEL hCAuthChannel,
                                     UINT InputDataSize, CONST VOID *pInputData,
                                     UINT OutputDataSize, VOID *pOutputData)
{
   (void) hDevice;
   (void) hCAuthChannel;
   (void) InputDataSize;
   (void) pInputData;
   (void) OutputDataSize;
   (void) pOutputData;
   LOG_ENTRYPOINT();
   CRYPT_NO_OBJECT("QueryAuthenticatedChannel");
   return E_NOTIMPL;
}

HRESULT APIENTRY
VideoCryptoConfigureAuthenticatedChannel(D3D10DDI_HDEVICE hDevice,
                                         D3D11_1DDI_HAUTHCHANNEL hCAuthChannel,
                                         UINT InputDataSize, CONST VOID *pInputData,
                                         D3D11_1DDI_AUTHENTICATED_CONFIGURE_OUTPUT *pOutputData)
{
   (void) hDevice;
   (void) hCAuthChannel;
   (void) InputDataSize;
   (void) pInputData;
   (void) pOutputData;
   LOG_ENTRYPOINT();
   CRYPT_NO_OBJECT("ConfigureAuthenticatedChannel");
   return E_NOTIMPL;
}
