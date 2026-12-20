/*
 * Copyright © Microsoft Corporation
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice (including the next
 * paragraph) shall be included in all copies or substantial portions of the
 * Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
 * THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
 * DEALINGS IN THE SOFTWARE.
 */

// SPDX-License-Identifier: MIT

#include <strmif.h>
#include "../hmft_entrypoints.h"
#include <gtest/gtest.h>
#include "hmft_test_helpers.h"

// 设备管理器装的是 D3D11 设备时编码器走 D3D11 输入路径：输入不可共享时拷进它自建的共享纹理，
// 每帧的就绪经共享栅栏交给 D3D12 一侧。这里每帧交一张 NV12 纹理，与录屏管线交出视频
// 处理器输出的做法相同。
// 本机只核帧数进出与不挂起：两遍编码的开关（CODECAPI_AVEncVideoRateControlFramePreAnalysis）
// 在这台机器的编码能力里不支持，返回 0x80070057，降采样 blit 这一路开不起来，因此 blit 的
// 输入等待值对不对要上板用 hmftenc -input gpu 与 D3D-PRES-CAPT:record-hwenc 判。
static void
EncodeD3D11InputFrames()
{
   HRESULT hr = S_OK;
   MFStartupHelper mfStartupHelper( hr );
   ASSERT_HRESULT_SUCCEEDED( hr );
   CFrameGenerator frameGenerator;

   ComPtr<CDX12EncHMFT> spMFT {};
   ComPtr<IMFDXGIDeviceManager> spDXGIMan {};
   ComPtr<ID3D11Device> spDevice11 {};
   ComPtr<ID3D11DeviceContext> spContext11 {};
   ComPtr<IMFAttributes> spAttrs {};
   ComPtr<IMFMediaType> spInType;
   ComPtr<IMFMediaType> spOutType;
   ComPtr<IMFMediaEvent> spEvent {};
   ComPtr<IMFMediaEventGenerator> spEventGenerator {};
   ComPtr<IMFSample> spInSample;
   uint32_t uiNeedInputCount = 0;
   uint32_t uiProcessInputCount = 0;
   uint32_t uiProcessOutputCount = 0;

   const uint32_t frameRateDiv = frameGenerator.m_uiDiv;
   const uint32_t frameRateNum = frameGenerator.m_uiNum;
   const uint32_t width = frameGenerator.m_uiWidth;
   const uint32_t height = frameGenerator.m_uiHeight;
   const uint32_t bitRate = frameGenerator.m_uiBitRate;

   bool bEndOfStream = false;

   hr = CreateD3D11Manager( &spDXGIMan, &spDevice11, &spContext11 );
   if( FAILED( hr ) )
   {
      GTEST_SKIP() << "no D3D11 device with video support on this machine";
   }

   spInType.Attach( CreateVideoMT( width, height, FOURCC_NV12, FALSE, frameRateNum, frameRateDiv ) );
   ASSERT_TRUE( spInType.Get() != nullptr );
#if MFT_CODEC_H264ENC
   spOutType.Attach( CreateVideoMT( width, height, FOURCC_H264, FALSE, frameRateNum, frameRateDiv, bitRate * 1024 ) );
#elif MFT_CODEC_H265ENC
   spOutType.Attach( CreateVideoMT( width, height, FOURCC_HEVC, FALSE, frameRateNum, frameRateDiv, bitRate * 1024 ) );
#elif MFT_CODEC_AV1ENC
   spOutType.Attach( CreateVideoMT( width, height, FOURCC_AV01, FALSE, frameRateNum, frameRateDiv, bitRate * 1024 ) );
#else
#error MFT_CODEC_xxx must be defined
#endif
   ASSERT_TRUE( spOutType.Get() != nullptr );

   CHECKHR_GOTO( CDX12EncHMFT::CreateInstance( &spMFT ), done );
   CHECKHR_GOTO( spMFT->GetAttributes( &spAttrs ), done );

   UINT32 bAsync;
   if( S_OK == spAttrs->GetUINT32( MF_TRANSFORM_ASYNC, &bAsync ) && bAsync )
   {
      CHECKHR_GOTO( spAttrs->SetUINT32( MF_TRANSFORM_ASYNC_UNLOCK, TRUE ), done );
   }

   CHECKHR_GOTO( spMFT->ProcessMessage( MFT_MESSAGE_SET_D3D_MANAGER, (ULONG_PTR) spDXGIMan.Get() ), done );
   CHECKHR_GOTO( spMFT->SetOutputType( 0, spOutType.Get(), 0 ), done );
   CHECKHR_GOTO( spMFT->SetInputType( 0, spInType.Get(), 0 ), done );
   CHECKHR_GOTO( spMFT.As( &spEventGenerator ), done );
   CHECKHR_GOTO( spMFT->ProcessMessage( MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0 ), done );
   CHECKHR_GOTO( spMFT->ProcessMessage( MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0 ), done );

   for( ;; )
   {
      MediaEventType eventType = 0;
      DWORD status = 0;
      MFT_OUTPUT_DATA_BUFFER OutputDataBuf = { 0 };

      if( bEndOfStream )
      {
         if( uiProcessInputCount == uiProcessOutputCount )
         {
            break;
         }
         CHECKHR_GOTO( spEventGenerator->GetEvent( 0, &spEvent ), done );
         CHECKHR_GOTO( spEvent->GetType( &eventType ), done );
         if( eventType != METransformHaveOutput && eventType != METransformDrainComplete )
         {
            continue;
         }
      }
      else if( uiNeedInputCount > uiProcessInputCount && uiProcessInputCount == uiProcessOutputCount )
      {
         uiNeedInputCount--;
         eventType = METransformNeedInput;
      }
      else
      {
         CHECKHR_GOTO( spEventGenerator->GetEvent( 0, &spEvent ), done );
         CHECKHR_GOTO( spEvent->GetType( &eventType ), done );
      }

      if( eventType == METransformNeedInput )
      {
         uiNeedInputCount++;
         hr = frameGenerator.GenerateGPUFrame( spDevice11.Get(), spContext11.Get(), &spInSample, &bEndOfStream );
         if( FAILED( hr ) )
         {
            GTEST_SKIP() << "the machine cannot create the NV12 input texture of this path, hr=" << (unsigned long) hr;
         }

         if( !bEndOfStream )
         {
            CHECKHR_GOTO( spMFT->ProcessInput( 0, spInSample.Get(), 0 ), done );
            uiProcessInputCount++;
            spInSample.Reset();
         }
         else
         {
            CHECKHR_GOTO( spMFT->ProcessMessage( MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0 ), done );
            CHECKHR_GOTO( spMFT->ProcessMessage( MFT_MESSAGE_COMMAND_DRAIN, 0 ), done );
         }
      }
      else if( eventType == METransformHaveOutput )
      {
         hr = spMFT->ProcessOutput( 0, 1, &OutputDataBuf, &status );
         if( MF_E_TRANSFORM_STREAM_CHANGE == hr )
         {
            ComPtr<IMFMediaType> spNewOutputType;
            CHECKHR_GOTO( spMFT->GetOutputAvailableType( 0, 0, &spNewOutputType ), done );
            CHECKHR_GOTO( spMFT->SetOutputType( 0, spNewOutputType.Get(), 0 ), done );
            continue;
         }
         CHECKHR_GOTO( hr, done );
         ASSERT_TRUE( OutputDataBuf.pSample != nullptr );
         uiProcessOutputCount++;
         OutputDataBuf.pSample->Release();
      }
      else if( eventType == METransformDrainComplete )
      {
         CHECKHR_GOTO( spMFT->ProcessMessage( MFT_MESSAGE_COMMAND_FLUSH, 0 ), done );
         break;
      }
      else
      {
         CHECKHR_GOTO( E_FAIL, done );
      }

      spEvent.Reset();
   }

   CHECKHR_GOTO( spMFT->ProcessMessage( MFT_MESSAGE_SET_D3D_MANAGER, (ULONG_PTR) NULL ), done );

   // 交进去的每一帧都要出来：排空时丢帧，或某一批没上 GPU，都会在这里少一帧。
   ASSERT_EQ( uiProcessInputCount, uiProcessOutputCount );
   ASSERT_GT( uiProcessOutputCount, 0u );

done:
   ASSERT_HRESULT_SUCCEEDED( hr );
}

TEST( MediaFoundationEntrypoint, VerifyD3D11InputCopyPath )
{
   EncodeD3D11InputFrames();
}
