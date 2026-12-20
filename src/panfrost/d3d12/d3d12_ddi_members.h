/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 十张 DDI 表、十二份成员名单（DXGI 三版各一份，视频五张各一份）与一份
 * 视频永久桩名单（模块文档 rk3588gpu-win/docs/d3d12/loading/ddi-tables/）。
 *
 * 由脚本生成，不要手改。生成命令（在 mesa 工作树根执行）：
 *   python -I src/panfrost/d3d12/gen_ddi_members.py \
 *       --wdk-um <WDK 的 um 目录> --sdk-um <SDK 的 um 目录>
 * 校验已提交的文件与生成结果一致：同一命令加 --check。
 *
 * 来源（只读成员名，不解析函数原型）：
 *   D3D12DDI_DEVICE_FUNCS_CORE_0109                  设备核心表，0109 版，124 项
 *   D3D12DDI_COMMAND_LIST_FUNCS_3D_0108              命令列表表，0108 版，75 项
 *   D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001           命令队列表，0001 版，7 项
 *   DXGI1_4_DDI_BASE_FUNCTIONS                       DXGI 表，1.4 版，21 项
 *   DXGI1_5_DDI_BASE_FUNCTIONS                       DXGI 表，1.5 版，22 项
 *   DXGI1_6_1_DDI_BASE_FUNCTIONS                     DXGI 表，1.6.1 版，22 项
 *   D3D12DDI_EXTENDED_FEATURES_FUNCS_0096            扩展特性表，0096 版，4 项
 *   D3D12DDI_DEVICE_FUNCS_VIDEO_0082_0               设备视频表，0082_0 版，26 项
 *   D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_DECODE_0094    视频解码命令列表表，0094 版，15 项
 *   D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_PROCESS_0094   视频处理命令列表表，0094 版，15 项
 *   D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_ENCODE_0094    视频编码命令列表表，0094 版，18 项
 *   D3D12DDI_COMMAND_QUEUE_FUNCS_VIDEO_0020          视频队列表，0020 版（解码、处理、编码三种表类型共用），5 项
 *
 * 每份名单一个 X 宏，每项是"成员名, 表内序号"。DXGI 三版的槽位数与大小
 * 是前缀关系，但槽 9、16、20 的成员名或原型不同，三版各一份名单。命令
 * 队列表的 pfnUnused 与 pfnUnused2 是 void* 占位（WDK 头里该表的两个
 * 占位项），仍列在名单里：桩把它们置空，不写日志、不计数。视频队列表的
 * 解码、处理、编码三种表类型（11、13、22）共用一个结构，一份名单。
 *
 * 五张视频表另有一份永久桩名单 D3D12_DDI_VIDEO_PERMANENT_STUBS：运动估计、
 * 视频扩展命令与受保护会话的 21 项，能力报"不支持"，video 区与以后的
 * 包都不装它们，表里保持类型正确的桩。每项是"表宏名, 成员名"（无序号，
 * 表宏名可与 _MEMBERS 拼出该表的名单），按表的次序、表内按成员序号排。
 *
 * 文档：D12-LOAD-DDI
 */

#ifndef D3D12_DDI_MEMBERS_H
#define D3D12_DDI_MEMBERS_H

#define D3D12_DDI_DEVICE_CORE_MEMBERS(X) \
   X(pfnCheckFormatSupport, 0) \
   X(pfnCheckMultisampleQualityLevels, 1) \
   X(pfnGetMipPacking, 2) \
   X(pfnCalcPrivateElementLayoutSize, 3) \
   X(pfnCreateElementLayout, 4) \
   X(pfnDestroyElementLayout, 5) \
   X(pfnCalcPrivateBlendStateSize, 6) \
   X(pfnCreateBlendState, 7) \
   X(pfnDestroyBlendState, 8) \
   X(pfnCalcPrivateDepthStencilStateSize, 9) \
   X(pfnCreateDepthStencilState, 10) \
   X(pfnDestroyDepthStencilState, 11) \
   X(pfnCalcPrivateRasterizerStateSize, 12) \
   X(pfnCreateRasterizerState, 13) \
   X(pfnDestroyRasterizerState, 14) \
   X(pfnCalcPrivateShaderSize, 15) \
   X(pfnCreateVertexShader, 16) \
   X(pfnCreatePixelShader, 17) \
   X(pfnCreateGeometryShader, 18) \
   X(pfnCreateComputeShader, 19) \
   X(pfnCalcPrivateGeometryShaderWithStreamOutput, 20) \
   X(pfnCreateGeometryShaderWithStreamOutput, 21) \
   X(pfnCalcPrivateTessellationShaderSize, 22) \
   X(pfnCreateHullShader, 23) \
   X(pfnCreateDomainShader, 24) \
   X(pfnDestroyShader, 25) \
   X(pfnCalcPrivateCommandQueueSize, 26) \
   X(pfnCreateCommandQueue, 27) \
   X(pfnDestroyCommandQueue, 28) \
   X(pfnCalcPrivateCommandPoolSize, 29) \
   X(pfnCreateCommandPool, 30) \
   X(pfnDestroyCommandPool, 31) \
   X(pfnResetCommandPool, 32) \
   X(pfnCalcPrivatePipelineStateSize, 33) \
   X(pfnCreatePipelineState, 34) \
   X(pfnDestroyPipelineState, 35) \
   X(pfnCalcPrivateCommandListSize, 36) \
   X(pfnCreateCommandList, 37) \
   X(pfnDestroyCommandList, 38) \
   X(pfnCalcPrivateFenceSize, 39) \
   X(pfnCreateFence, 40) \
   X(pfnDestroyFence, 41) \
   X(pfnCalcPrivateDescriptorHeapSize, 42) \
   X(pfnCreateDescriptorHeap, 43) \
   X(pfnDestroyDescriptorHeap, 44) \
   X(pfnGetDescriptorSizeInBytes, 45) \
   X(pfnGetCPUDescriptorHandleForHeapStart, 46) \
   X(pfnGetGPUDescriptorHandleForHeapStart, 47) \
   X(pfnCreateShaderResourceView, 48) \
   X(pfnCreateConstantBufferView, 49) \
   X(pfnCreateSampler, 50) \
   X(pfnCreateUnorderedAccessView, 51) \
   X(pfnCreateRenderTargetView, 52) \
   X(pfnCreateDepthStencilView, 53) \
   X(pfnCalcPrivateRootSignatureSize, 54) \
   X(pfnCreateRootSignature, 55) \
   X(pfnDestroyRootSignature, 56) \
   X(pfnMapHeap, 57) \
   X(pfnUnmapHeap, 58) \
   X(pfnCalcPrivateHeapAndResourceSizes, 59) \
   X(pfnCreateHeapAndResource, 60) \
   X(pfnDestroyHeapAndResource, 61) \
   X(pfnMakeResident, 62) \
   X(pfnEvict, 63) \
   X(pfnCalcPrivateOpenedHeapAndResourceSizes, 64) \
   X(pfnOpenHeapAndResource, 65) \
   X(pfnCopyDescriptors, 66) \
   X(pfnCopyDescriptorsSimple, 67) \
   X(pfnCalcPrivateQueryHeapSize, 68) \
   X(pfnCreateQueryHeap, 69) \
   X(pfnDestroyQueryHeap, 70) \
   X(pfnCalcPrivateCommandSignatureSize, 71) \
   X(pfnCreateCommandSignature, 72) \
   X(pfnDestroyCommandSignature, 73) \
   X(pfnCheckResourceVirtualAddress, 74) \
   X(pfnCheckResourceAllocationInfo, 75) \
   X(pfnCheckSubresourceInfo, 76) \
   X(pfnCheckExistingResourceAllocationInfo, 77) \
   X(pfnOfferResources, 78) \
   X(pfnReclaimResources, 79) \
   X(pfnGetImplicitPhysicalAdapterMask, 80) \
   X(pfnGetPresentPrivateDriverDataSize, 81) \
   X(pfnQueryNodeMap, 82) \
   X(pfnRetrieveShaderComment, 83) \
   X(pfnCheckResourceAllocationHandle, 84) \
   X(pfnCalcPrivatePipelineLibrarySize, 85) \
   X(pfnCreatePipelineLibrary, 86) \
   X(pfnDestroyPipelineLibrary, 87) \
   X(pfnAddPipelineStateToLibrary, 88) \
   X(pfnCalcSerializedLibrarySize, 89) \
   X(pfnSerializeLibrary, 90) \
   X(pfnGetDebugAllocationInfo, 91) \
   X(pfnCalcPrivateCommandRecorderSize, 92) \
   X(pfnCreateCommandRecorder, 93) \
   X(pfnDestroyCommandRecorder, 94) \
   X(pfnCommandRecorderSetCommandPoolAsTarget, 95) \
   X(pfnCalcPrivateSchedulingGroupSize, 96) \
   X(pfnCreateSchedulingGroup, 97) \
   X(pfnDestroySchedulingGroup, 98) \
   X(pfnEnumerateMetaCommands, 99) \
   X(pfnEnumerateMetaCommandParameters, 100) \
   X(pfnCalcPrivateMetaCommandSize, 101) \
   X(pfnCreateMetaCommand, 102) \
   X(pfnDestroyMetaCommand, 103) \
   X(pfnGetMetaCommandRequiredParameterInfo, 104) \
   X(pfnCalcPrivateStateObjectSize, 105) \
   X(pfnCreateStateObject, 106) \
   X(pfnDestroyStateObject, 107) \
   X(pfnGetRaytracingAccelerationStructurePrebuildInfo, 108) \
   X(pfnCheckDriverMatchingIdentifier, 109) \
   X(pfnGetShaderIdentifier, 110) \
   X(pfnGetShaderStackSize, 111) \
   X(pfnGetPipelineStackSize, 112) \
   X(pfnSetPipelineStackSize, 113) \
   X(pfnSetBackgroundProcessingMode, 114) \
   X(pfnCalcPrivateAddToStateObjectSize, 115) \
   X(pfnAddToStateObject, 116) \
   X(pfnCreateSamplerFeedbackUnorderedAccessView, 117) \
   X(pfnCreateAmplificationShader, 118) \
   X(pfnCreateMeshShader, 119) \
   X(pfnCalcPrivateMeshShaderSize, 120) \
   X(pfnImplicitShaderCacheControl, 121) \
   X(pfnGetProgramIdentifier, 122) \
   X(pfnGetWorkGraphMemoryRequirements, 123)

#define D3D12_DDI_DEVICE_CORE_MEMBER_COUNT 124

#define D3D12_DDI_COMMAND_LIST_MEMBERS(X) \
   X(pfnCloseCommandList, 0) \
   X(pfnResetCommandList, 1) \
   X(pfnDrawInstanced, 2) \
   X(pfnDrawIndexedInstanced, 3) \
   X(pfnDispatch, 4) \
   X(pfnClearUnorderedAccessViewUint, 5) \
   X(pfnClearUnorderedAccessViewFloat, 6) \
   X(pfnClearRenderTargetView, 7) \
   X(pfnClearDepthStencilView, 8) \
   X(pfnDiscardResource, 9) \
   X(pfnCopyTextureRegion, 10) \
   X(pfnResourceCopy, 11) \
   X(pfnCopyTiles, 12) \
   X(pfnCopyBufferRegion, 13) \
   X(pfnResourceResolveSubresource, 14) \
   X(pfnExecuteBundle, 15) \
   X(pfnExecuteIndirect, 16) \
   X(pfnResourceBarrier, 17) \
   X(pfnBlt, 18) \
   X(pfnPresent, 19) \
   X(pfnBeginQuery, 20) \
   X(pfnEndQuery, 21) \
   X(pfnResolveQueryData, 22) \
   X(pfnSetPredication, 23) \
   X(pfnIaSetTopology, 24) \
   X(pfnRsSetViewports, 25) \
   X(pfnRsSetScissorRects, 26) \
   X(pfnOmSetBlendFactor, 27) \
   X(pfnOmSetStencilRef, 28) \
   X(pfnSetPipelineState, 29) \
   X(pfnSetDescriptorHeaps, 30) \
   X(pfnSetComputeRootSignature, 31) \
   X(pfnSetGraphicsRootSignature, 32) \
   X(pfnSetComputeRootDescriptorTable, 33) \
   X(pfnSetGraphicsRootDescriptorTable, 34) \
   X(pfnSetComputeRoot32BitConstant, 35) \
   X(pfnSetGraphicsRoot32BitConstant, 36) \
   X(pfnSetComputeRoot32BitConstants, 37) \
   X(pfnSetGraphicsRoot32BitConstants, 38) \
   X(pfnSetComputeRootConstantBufferView, 39) \
   X(pfnSetGraphicsRootConstantBufferView, 40) \
   X(pfnSetComputeRootShaderResourceView, 41) \
   X(pfnSetGraphicsRootShaderResourceView, 42) \
   X(pfnSetComputeRootUnorderedAccessView, 43) \
   X(pfnSetGraphicsRootUnorderedAccessView, 44) \
   X(pfnIASetIndexBuffer, 45) \
   X(pfnIASetVertexBuffers, 46) \
   X(pfnSOSetTargets, 47) \
   X(pfnOMSetRenderTargets, 48) \
   X(pfnSetMarker, 49) \
   X(pfnClearRootArguments, 50) \
   X(pfnAtomicCopyBufferRegion, 51) \
   X(pfnOMSetDepthBounds, 52) \
   X(pfnSetSamplePositions, 53) \
   X(pfnResourceResolveSubresourceRegion, 54) \
   X(pfnSetProtectedResourceSession, 55) \
   X(pfnWriteBufferImmediate, 56) \
   X(pfnSetViewInstanceMask, 57) \
   X(pfnInitializeMetaCommand, 58) \
   X(pfnExecuteMetaCommand, 59) \
   X(pfnBuildRaytracingAccelerationStructure, 60) \
   X(pfnEmitRaytracingAccelerationStructurePostbuildInfo, 61) \
   X(pfnCopyRaytracingAccelerationStructure, 62) \
   X(pfnSetPipelineState1, 63) \
   X(pfnDispatchRays, 64) \
   X(pfnRSSetShadingRate, 65) \
   X(pfnRSSetShadingRateImage, 66) \
   X(pfnDispatchMesh, 67) \
   X(pfnBarrier, 68) \
   X(pfnOmSetAlphaBlendFactor, 69) \
   X(pfnOmSetFrontAndBackStencilRef, 70) \
   X(pfnRSSetDepthBias, 71) \
   X(pfnIASetIndexBufferStripCutValue, 72) \
   X(pfnSetProgram, 73) \
   X(pfnDispatchGraph, 74)

#define D3D12_DDI_COMMAND_LIST_MEMBER_COUNT 75

#define D3D12_DDI_COMMAND_QUEUE_MEMBERS(X) \
   X(pfnExecuteCommandLists, 0) \
   X(pfnUnused, 1) \
   X(pfnUnused2, 2) \
   X(pfnUpdateTileMappings, 3) \
   X(pfnCopyTileMappings, 4) \
   X(pfnSignalFence, 5) \
   X(pfnWaitForFence, 6)

#define D3D12_DDI_COMMAND_QUEUE_MEMBER_COUNT 7

#define D3D12_DDI_DXGI_1_4_MEMBERS(X) \
   X(pfnPresent, 0) \
   X(pfnGetGammaCaps, 1) \
   X(pfnSetDisplayMode, 2) \
   X(pfnSetResourcePriority, 3) \
   X(pfnQueryResourceResidency, 4) \
   X(pfnRotateResourceIdentities, 5) \
   X(pfnBlt, 6) \
   X(pfnResolveSharedResource, 7) \
   X(pfnBlt1, 8) \
   X(pfnOfferResources, 9) \
   X(pfnReclaimResources, 10) \
   X(pfnGetMultiplaneOverlayCaps, 11) \
   X(pfnGetMultiplaneOverlayGroupCaps, 12) \
   X(pfnReserved1, 13) \
   X(pfnPresentMultiplaneOverlay, 14) \
   X(pfnReserved2, 15) \
   X(pfnPresent1, 16) \
   X(pfnCheckPresentDurationSupport, 17) \
   X(pfnTrimResidencySet, 18) \
   X(pfnCheckMultiplaneOverlayColorSpaceSupport, 19) \
   X(pfnPresentMultiplaneOverlay1, 20)

#define D3D12_DDI_DXGI_1_4_MEMBER_COUNT 21

#define D3D12_DDI_DXGI_1_5_MEMBERS(X) \
   X(pfnPresent, 0) \
   X(pfnGetGammaCaps, 1) \
   X(pfnSetDisplayMode, 2) \
   X(pfnSetResourcePriority, 3) \
   X(pfnQueryResourceResidency, 4) \
   X(pfnRotateResourceIdentities, 5) \
   X(pfnBlt, 6) \
   X(pfnResolveSharedResource, 7) \
   X(pfnBlt1, 8) \
   X(pfnOfferResources1, 9) \
   X(pfnReclaimResources, 10) \
   X(pfnGetMultiplaneOverlayCaps, 11) \
   X(pfnGetMultiplaneOverlayGroupCaps, 12) \
   X(pfnReserved1, 13) \
   X(pfnPresentMultiplaneOverlay, 14) \
   X(pfnReserved2, 15) \
   X(pfnPresent1, 16) \
   X(pfnCheckPresentDurationSupport, 17) \
   X(pfnTrimResidencySet, 18) \
   X(pfnCheckMultiplaneOverlayColorSpaceSupport, 19) \
   X(pfnPresentMultiplaneOverlay1, 20) \
   X(pfnReclaimResources1, 21)

#define D3D12_DDI_DXGI_1_5_MEMBER_COUNT 22

#define D3D12_DDI_DXGI_1_6_1_MEMBERS(X) \
   X(pfnPresent, 0) \
   X(pfnGetGammaCaps, 1) \
   X(pfnSetDisplayMode, 2) \
   X(pfnSetResourcePriority, 3) \
   X(pfnQueryResourceResidency, 4) \
   X(pfnRotateResourceIdentities, 5) \
   X(pfnBlt, 6) \
   X(pfnResolveSharedResource, 7) \
   X(pfnBlt1, 8) \
   X(pfnOfferResources1, 9) \
   X(pfnReclaimResources, 10) \
   X(pfnGetMultiplaneOverlayCaps, 11) \
   X(pfnGetMultiplaneOverlayGroupCaps, 12) \
   X(pfnReserved1, 13) \
   X(pfnPresentMultiplaneOverlay, 14) \
   X(pfnReserved2, 15) \
   X(pfnPresent1, 16) \
   X(pfnCheckPresentDurationSupport, 17) \
   X(pfnTrimResidencySet, 18) \
   X(pfnCheckMultiplaneOverlayColorSpaceSupport, 19) \
   X(pfnPresentMultiplaneOverlay1, 20) \
   X(pfnReclaimResources1, 21)

#define D3D12_DDI_DXGI_1_6_1_MEMBER_COUNT 22

#define D3D12_DDI_EXTENDED_FEATURES_0096_MEMBERS(X) \
   X(pfnGetSupportedExtendedFeatures, 0) \
   X(pfnGetSupportedExtendedFeatureVersions, 1) \
   X(pfnEnableExtendedFeature, 2) \
   X(pfnSetExtendedFeatureCallbacks, 3)

#define D3D12_DDI_EXTENDED_FEATURES_0096_MEMBER_COUNT 4

#define D3D12_DDI_VIDEO_DEVICE_MEMBERS(X) \
   X(pfnGetCaps, 0) \
   X(pfnCalcPrivateVideoDecoderSize, 1) \
   X(pfnCreateVideoDecoder, 2) \
   X(pfnDestroyVideoDecoder, 3) \
   X(pfnCalcPrivateVideoDecoderHeapSize, 4) \
   X(pfnCreateVideoDecoderHeap, 5) \
   X(pfnDestroyVideoDecoderHeap, 6) \
   X(pfnCalcPrivateVideoProcessorSize, 7) \
   X(pfnCreateVideoProcessor, 8) \
   X(pfnDestroyVideoProcessor, 9) \
   X(pfnCalcPrivateVideoMotionEstimatorSize, 10) \
   X(pfnCreateVideoMotionEstimator, 11) \
   X(pfnDestroyVideoMotionEstimator, 12) \
   X(pfnCalcPrivateVideoMotionVectorHeapSize, 13) \
   X(pfnCreateVideoMotionVectorHeap, 14) \
   X(pfnDestroyVideoMotionVectorHeap, 15) \
   X(pfnCalcPrivateVideoExtensionCommandSize, 16) \
   X(pfnCreateVideoExtensionCommand, 17) \
   X(pfnDestroyVideoExtensionCommand, 18) \
   X(pfnExecuteDeviceVideoExtensionCommand, 19) \
   X(pfnCalcPrivateVideoEncoderSize, 20) \
   X(pfnCreateVideoEncoder, 21) \
   X(pfnDestroyVideoEncoder, 22) \
   X(pfnCalcPrivateVideoEncoderHeapSize, 23) \
   X(pfnCreateVideoEncoderHeap, 24) \
   X(pfnDestroyVideoEncoderHeap, 25)

#define D3D12_DDI_VIDEO_DEVICE_MEMBER_COUNT 26

#define D3D12_DDI_VIDEO_DECODE_LIST_MEMBERS(X) \
   X(pfnCloseCommandList, 0) \
   X(pfnResetCommandList, 1) \
   X(pfnDiscardResource, 2) \
   X(pfnSetMarker, 3) \
   X(pfnSetPredication, 4) \
   X(pfnBeginQuery, 5) \
   X(pfnEndQuery, 6) \
   X(pfnResolveQueryData, 7) \
   X(pfnResourceBarrier, 8) \
   X(pfnDecodeFrame, 9) \
   X(pfnSetProtectedResourceSession, 10) \
   X(pfnWriteBufferImmediate, 11) \
   X(pfnInitializeVideoExtensionCommand, 12) \
   X(pfnExecuteVideoExtensionCommand, 13) \
   X(pfnBarrier, 14)

#define D3D12_DDI_VIDEO_DECODE_LIST_MEMBER_COUNT 15

#define D3D12_DDI_VIDEO_PROCESS_LIST_MEMBERS(X) \
   X(pfnCloseCommandList, 0) \
   X(pfnResetCommandList, 1) \
   X(pfnDiscardResource, 2) \
   X(pfnSetMarker, 3) \
   X(pfnSetPredication, 4) \
   X(pfnBeginQuery, 5) \
   X(pfnEndQuery, 6) \
   X(pfnResolveQueryData, 7) \
   X(pfnResourceBarrier, 8) \
   X(pfnProcessFrame, 9) \
   X(pfnSetProtectedResourceSession, 10) \
   X(pfnWriteBufferImmediate, 11) \
   X(pfnInitializeVideoExtensionCommand, 12) \
   X(pfnExecuteVideoExtensionCommand, 13) \
   X(pfnBarrier, 14)

#define D3D12_DDI_VIDEO_PROCESS_LIST_MEMBER_COUNT 15

#define D3D12_DDI_VIDEO_ENCODE_LIST_MEMBERS(X) \
   X(pfnCloseCommandList, 0) \
   X(pfnResetCommandList, 1) \
   X(pfnDiscardResource, 2) \
   X(pfnSetMarker, 3) \
   X(pfnSetPredication, 4) \
   X(pfnBeginQuery, 5) \
   X(pfnEndQuery, 6) \
   X(pfnResolveQueryData, 7) \
   X(pfnResourceBarrier, 8) \
   X(pfnEstimateMotion, 9) \
   X(pfnSetProtectedResourceSession, 10) \
   X(pfnWriteBufferImmediate, 11) \
   X(pfnResolveVideoMotionVectorHeap, 12) \
   X(pfnInitializeVideoExtensionCommand, 13) \
   X(pfnExecuteVideoExtensionCommand, 14) \
   X(pfnResolveEncoderOutputMetadata, 15) \
   X(pfnEncodeFrame, 16) \
   X(pfnBarrier, 17)

#define D3D12_DDI_VIDEO_ENCODE_LIST_MEMBER_COUNT 18

#define D3D12_DDI_VIDEO_QUEUE_MEMBERS(X) \
   X(pfnExecuteCommandLists, 0) \
   X(pfnUpdateTileMappings, 1) \
   X(pfnCopyTileMappings, 2) \
   X(pfnSignalFence, 3) \
   X(pfnWaitForFence, 4)

#define D3D12_DDI_VIDEO_QUEUE_MEMBER_COUNT 5

/* D3D12_DDI_DEVICE_CORE_0111：设备核心表，0111 版。同型、换型、新增三类按同一下标比较（成员名与函数指针
 * 类型名都相同是同型；成员名相同而类型名不同是换型；基表没有的下标
 * 是新增）。换型项由所在模块的入口装：设备核心表与视频表的入口名按
 * d3d12_ddi_<档>_<成员名> 约定，名单里有而入口没写时编译失败；命令列
 * 表 0114 版的入口由 d3d12_ddi_bypass.cpp 的函数模板按成员类型生成。 */
#define D3D12_DDI_DEVICE_CORE_0111_SAME(X) \
   X(pfnCheckFormatSupport, 0) \
   X(pfnCheckMultisampleQualityLevels, 1) \
   X(pfnGetMipPacking, 2) \
   X(pfnCalcPrivateElementLayoutSize, 3) \
   X(pfnCreateElementLayout, 4) \
   X(pfnDestroyElementLayout, 5) \
   X(pfnCalcPrivateBlendStateSize, 6) \
   X(pfnCreateBlendState, 7) \
   X(pfnDestroyBlendState, 8) \
   X(pfnCalcPrivateDepthStencilStateSize, 9) \
   X(pfnCreateDepthStencilState, 10) \
   X(pfnDestroyDepthStencilState, 11) \
   X(pfnCalcPrivateRasterizerStateSize, 12) \
   X(pfnCreateRasterizerState, 13) \
   X(pfnDestroyRasterizerState, 14) \
   X(pfnCalcPrivateShaderSize, 15) \
   X(pfnCreateVertexShader, 16) \
   X(pfnCreatePixelShader, 17) \
   X(pfnCreateGeometryShader, 18) \
   X(pfnCreateComputeShader, 19) \
   X(pfnCalcPrivateGeometryShaderWithStreamOutput, 20) \
   X(pfnCreateGeometryShaderWithStreamOutput, 21) \
   X(pfnCalcPrivateTessellationShaderSize, 22) \
   X(pfnCreateHullShader, 23) \
   X(pfnCreateDomainShader, 24) \
   X(pfnDestroyShader, 25) \
   X(pfnCalcPrivateCommandQueueSize, 26) \
   X(pfnCreateCommandQueue, 27) \
   X(pfnDestroyCommandQueue, 28) \
   X(pfnCalcPrivateCommandPoolSize, 29) \
   X(pfnCreateCommandPool, 30) \
   X(pfnDestroyCommandPool, 31) \
   X(pfnResetCommandPool, 32) \
   X(pfnCalcPrivatePipelineStateSize, 33) \
   X(pfnCreatePipelineState, 34) \
   X(pfnDestroyPipelineState, 35) \
   X(pfnCalcPrivateCommandListSize, 36) \
   X(pfnCreateCommandList, 37) \
   X(pfnDestroyCommandList, 38) \
   X(pfnCalcPrivateFenceSize, 39) \
   X(pfnCreateFence, 40) \
   X(pfnDestroyFence, 41) \
   X(pfnCalcPrivateDescriptorHeapSize, 42) \
   X(pfnCreateDescriptorHeap, 43) \
   X(pfnDestroyDescriptorHeap, 44) \
   X(pfnGetDescriptorSizeInBytes, 45) \
   X(pfnGetCPUDescriptorHandleForHeapStart, 46) \
   X(pfnGetGPUDescriptorHandleForHeapStart, 47) \
   X(pfnCreateShaderResourceView, 48) \
   X(pfnCreateConstantBufferView, 49) \
   X(pfnCreateSampler, 50) \
   X(pfnCreateUnorderedAccessView, 51) \
   X(pfnCreateRenderTargetView, 52) \
   X(pfnCreateDepthStencilView, 53) \
   X(pfnCalcPrivateRootSignatureSize, 54) \
   X(pfnCreateRootSignature, 55) \
   X(pfnDestroyRootSignature, 56) \
   X(pfnMapHeap, 57) \
   X(pfnUnmapHeap, 58) \
   X(pfnDestroyHeapAndResource, 61) \
   X(pfnMakeResident, 62) \
   X(pfnEvict, 63) \
   X(pfnCalcPrivateOpenedHeapAndResourceSizes, 64) \
   X(pfnOpenHeapAndResource, 65) \
   X(pfnCopyDescriptors, 66) \
   X(pfnCopyDescriptorsSimple, 67) \
   X(pfnCalcPrivateQueryHeapSize, 68) \
   X(pfnCreateQueryHeap, 69) \
   X(pfnDestroyQueryHeap, 70) \
   X(pfnCalcPrivateCommandSignatureSize, 71) \
   X(pfnCreateCommandSignature, 72) \
   X(pfnDestroyCommandSignature, 73) \
   X(pfnCheckResourceVirtualAddress, 74) \
   X(pfnCheckSubresourceInfo, 76) \
   X(pfnCheckExistingResourceAllocationInfo, 77) \
   X(pfnOfferResources, 78) \
   X(pfnReclaimResources, 79) \
   X(pfnGetImplicitPhysicalAdapterMask, 80) \
   X(pfnGetPresentPrivateDriverDataSize, 81) \
   X(pfnQueryNodeMap, 82) \
   X(pfnRetrieveShaderComment, 83) \
   X(pfnCheckResourceAllocationHandle, 84) \
   X(pfnCalcPrivatePipelineLibrarySize, 85) \
   X(pfnCreatePipelineLibrary, 86) \
   X(pfnDestroyPipelineLibrary, 87) \
   X(pfnAddPipelineStateToLibrary, 88) \
   X(pfnCalcSerializedLibrarySize, 89) \
   X(pfnSerializeLibrary, 90) \
   X(pfnGetDebugAllocationInfo, 91) \
   X(pfnCalcPrivateCommandRecorderSize, 92) \
   X(pfnCreateCommandRecorder, 93) \
   X(pfnDestroyCommandRecorder, 94) \
   X(pfnCommandRecorderSetCommandPoolAsTarget, 95) \
   X(pfnCalcPrivateSchedulingGroupSize, 96) \
   X(pfnCreateSchedulingGroup, 97) \
   X(pfnDestroySchedulingGroup, 98) \
   X(pfnEnumerateMetaCommands, 99) \
   X(pfnEnumerateMetaCommandParameters, 100) \
   X(pfnCalcPrivateMetaCommandSize, 101) \
   X(pfnCreateMetaCommand, 102) \
   X(pfnDestroyMetaCommand, 103) \
   X(pfnGetMetaCommandRequiredParameterInfo, 104) \
   X(pfnCalcPrivateStateObjectSize, 105) \
   X(pfnCreateStateObject, 106) \
   X(pfnDestroyStateObject, 107) \
   X(pfnGetRaytracingAccelerationStructurePrebuildInfo, 108) \
   X(pfnCheckDriverMatchingIdentifier, 109) \
   X(pfnGetShaderIdentifier, 110) \
   X(pfnGetShaderStackSize, 111) \
   X(pfnGetPipelineStackSize, 112) \
   X(pfnSetPipelineStackSize, 113) \
   X(pfnSetBackgroundProcessingMode, 114) \
   X(pfnCalcPrivateAddToStateObjectSize, 115) \
   X(pfnAddToStateObject, 116) \
   X(pfnCreateSamplerFeedbackUnorderedAccessView, 117) \
   X(pfnCreateAmplificationShader, 118) \
   X(pfnCreateMeshShader, 119) \
   X(pfnCalcPrivateMeshShaderSize, 120) \
   X(pfnImplicitShaderCacheControl, 121) \
   X(pfnGetProgramIdentifier, 122) \
   X(pfnGetWorkGraphMemoryRequirements, 123)
#define D3D12_DDI_DEVICE_CORE_0111_CHANGED(X) \
   X(pfnCalcPrivateHeapAndResourceSizes, 59) \
   X(pfnCreateHeapAndResource, 60) \
   X(pfnCheckResourceAllocationInfo, 75)
#define D3D12_DDI_DEVICE_CORE_0111_NEW(X) \
   X(pfnGetTextureLayouts, 124)

/* D3D12_DDI_DEVICE_CORE_0112：设备核心表，0112 版。同型、换型、新增三类按同一下标比较（成员名与函数指针
 * 类型名都相同是同型；成员名相同而类型名不同是换型；基表没有的下标
 * 是新增）。换型项由所在模块的入口装：设备核心表与视频表的入口名按
 * d3d12_ddi_<档>_<成员名> 约定，名单里有而入口没写时编译失败；命令列
 * 表 0114 版的入口由 d3d12_ddi_bypass.cpp 的函数模板按成员类型生成。 */
#define D3D12_DDI_DEVICE_CORE_0112_SAME(X) \
   X(pfnCheckFormatSupport, 0) \
   X(pfnCheckMultisampleQualityLevels, 1) \
   X(pfnGetMipPacking, 2) \
   X(pfnCalcPrivateElementLayoutSize, 3) \
   X(pfnCreateElementLayout, 4) \
   X(pfnDestroyElementLayout, 5) \
   X(pfnCalcPrivateBlendStateSize, 6) \
   X(pfnCreateBlendState, 7) \
   X(pfnDestroyBlendState, 8) \
   X(pfnCalcPrivateDepthStencilStateSize, 9) \
   X(pfnCreateDepthStencilState, 10) \
   X(pfnDestroyDepthStencilState, 11) \
   X(pfnCalcPrivateRasterizerStateSize, 12) \
   X(pfnCreateRasterizerState, 13) \
   X(pfnDestroyRasterizerState, 14) \
   X(pfnCalcPrivateShaderSize, 15) \
   X(pfnCreateVertexShader, 16) \
   X(pfnCreatePixelShader, 17) \
   X(pfnCreateGeometryShader, 18) \
   X(pfnCreateComputeShader, 19) \
   X(pfnCalcPrivateGeometryShaderWithStreamOutput, 20) \
   X(pfnCreateGeometryShaderWithStreamOutput, 21) \
   X(pfnCalcPrivateTessellationShaderSize, 22) \
   X(pfnCreateHullShader, 23) \
   X(pfnCreateDomainShader, 24) \
   X(pfnDestroyShader, 25) \
   X(pfnCalcPrivateCommandQueueSize, 26) \
   X(pfnCreateCommandQueue, 27) \
   X(pfnDestroyCommandQueue, 28) \
   X(pfnCalcPrivateCommandPoolSize, 29) \
   X(pfnCreateCommandPool, 30) \
   X(pfnDestroyCommandPool, 31) \
   X(pfnResetCommandPool, 32) \
   X(pfnCalcPrivatePipelineStateSize, 33) \
   X(pfnCreatePipelineState, 34) \
   X(pfnDestroyPipelineState, 35) \
   X(pfnCalcPrivateCommandListSize, 36) \
   X(pfnCreateCommandList, 37) \
   X(pfnDestroyCommandList, 38) \
   X(pfnDestroyFence, 41) \
   X(pfnCalcPrivateDescriptorHeapSize, 42) \
   X(pfnCreateDescriptorHeap, 43) \
   X(pfnDestroyDescriptorHeap, 44) \
   X(pfnGetDescriptorSizeInBytes, 45) \
   X(pfnGetCPUDescriptorHandleForHeapStart, 46) \
   X(pfnGetGPUDescriptorHandleForHeapStart, 47) \
   X(pfnCreateShaderResourceView, 48) \
   X(pfnCreateConstantBufferView, 49) \
   X(pfnCreateSampler, 50) \
   X(pfnCreateUnorderedAccessView, 51) \
   X(pfnCreateRenderTargetView, 52) \
   X(pfnCreateDepthStencilView, 53) \
   X(pfnCalcPrivateRootSignatureSize, 54) \
   X(pfnCreateRootSignature, 55) \
   X(pfnDestroyRootSignature, 56) \
   X(pfnMapHeap, 57) \
   X(pfnUnmapHeap, 58) \
   X(pfnDestroyHeapAndResource, 61) \
   X(pfnMakeResident, 62) \
   X(pfnEvict, 63) \
   X(pfnCalcPrivateOpenedHeapAndResourceSizes, 64) \
   X(pfnOpenHeapAndResource, 65) \
   X(pfnCopyDescriptors, 66) \
   X(pfnCopyDescriptorsSimple, 67) \
   X(pfnCalcPrivateQueryHeapSize, 68) \
   X(pfnCreateQueryHeap, 69) \
   X(pfnDestroyQueryHeap, 70) \
   X(pfnCalcPrivateCommandSignatureSize, 71) \
   X(pfnCreateCommandSignature, 72) \
   X(pfnDestroyCommandSignature, 73) \
   X(pfnCheckResourceVirtualAddress, 74) \
   X(pfnCheckSubresourceInfo, 76) \
   X(pfnCheckExistingResourceAllocationInfo, 77) \
   X(pfnOfferResources, 78) \
   X(pfnReclaimResources, 79) \
   X(pfnGetImplicitPhysicalAdapterMask, 80) \
   X(pfnGetPresentPrivateDriverDataSize, 81) \
   X(pfnQueryNodeMap, 82) \
   X(pfnRetrieveShaderComment, 83) \
   X(pfnCheckResourceAllocationHandle, 84) \
   X(pfnCalcPrivatePipelineLibrarySize, 85) \
   X(pfnCreatePipelineLibrary, 86) \
   X(pfnDestroyPipelineLibrary, 87) \
   X(pfnAddPipelineStateToLibrary, 88) \
   X(pfnCalcSerializedLibrarySize, 89) \
   X(pfnSerializeLibrary, 90) \
   X(pfnGetDebugAllocationInfo, 91) \
   X(pfnCalcPrivateCommandRecorderSize, 92) \
   X(pfnCreateCommandRecorder, 93) \
   X(pfnDestroyCommandRecorder, 94) \
   X(pfnCommandRecorderSetCommandPoolAsTarget, 95) \
   X(pfnCalcPrivateSchedulingGroupSize, 96) \
   X(pfnCreateSchedulingGroup, 97) \
   X(pfnDestroySchedulingGroup, 98) \
   X(pfnEnumerateMetaCommands, 99) \
   X(pfnEnumerateMetaCommandParameters, 100) \
   X(pfnCalcPrivateMetaCommandSize, 101) \
   X(pfnCreateMetaCommand, 102) \
   X(pfnDestroyMetaCommand, 103) \
   X(pfnGetMetaCommandRequiredParameterInfo, 104) \
   X(pfnCalcPrivateStateObjectSize, 105) \
   X(pfnCreateStateObject, 106) \
   X(pfnDestroyStateObject, 107) \
   X(pfnGetRaytracingAccelerationStructurePrebuildInfo, 108) \
   X(pfnCheckDriverMatchingIdentifier, 109) \
   X(pfnGetShaderIdentifier, 110) \
   X(pfnGetShaderStackSize, 111) \
   X(pfnGetPipelineStackSize, 112) \
   X(pfnSetPipelineStackSize, 113) \
   X(pfnSetBackgroundProcessingMode, 114) \
   X(pfnCalcPrivateAddToStateObjectSize, 115) \
   X(pfnAddToStateObject, 116) \
   X(pfnCreateSamplerFeedbackUnorderedAccessView, 117) \
   X(pfnCreateAmplificationShader, 118) \
   X(pfnCreateMeshShader, 119) \
   X(pfnCalcPrivateMeshShaderSize, 120) \
   X(pfnImplicitShaderCacheControl, 121) \
   X(pfnGetProgramIdentifier, 122) \
   X(pfnGetWorkGraphMemoryRequirements, 123)
#define D3D12_DDI_DEVICE_CORE_0112_CHANGED(X) \
   X(pfnCalcPrivateFenceSize, 39) \
   X(pfnCreateFence, 40) \
   X(pfnCalcPrivateHeapAndResourceSizes, 59) \
   X(pfnCreateHeapAndResource, 60) \
   X(pfnCheckResourceAllocationInfo, 75)
#define D3D12_DDI_DEVICE_CORE_0112_NEW(X) \
   X(pfnGetTextureLayouts, 124)

/* D3D12_DDI_DEVICE_CORE_0113：设备核心表，0113 版。同型、换型、新增三类按同一下标比较（成员名与函数指针
 * 类型名都相同是同型；成员名相同而类型名不同是换型；基表没有的下标
 * 是新增）。换型项由所在模块的入口装：设备核心表与视频表的入口名按
 * d3d12_ddi_<档>_<成员名> 约定，名单里有而入口没写时编译失败；命令列
 * 表 0114 版的入口由 d3d12_ddi_bypass.cpp 的函数模板按成员类型生成。 */
#define D3D12_DDI_DEVICE_CORE_0113_SAME(X) \
   X(pfnCheckFormatSupport, 0) \
   X(pfnCheckMultisampleQualityLevels, 1) \
   X(pfnGetMipPacking, 2) \
   X(pfnCalcPrivateElementLayoutSize, 3) \
   X(pfnCreateElementLayout, 4) \
   X(pfnDestroyElementLayout, 5) \
   X(pfnCalcPrivateBlendStateSize, 6) \
   X(pfnCreateBlendState, 7) \
   X(pfnDestroyBlendState, 8) \
   X(pfnCalcPrivateDepthStencilStateSize, 9) \
   X(pfnCreateDepthStencilState, 10) \
   X(pfnDestroyDepthStencilState, 11) \
   X(pfnCalcPrivateRasterizerStateSize, 12) \
   X(pfnCreateRasterizerState, 13) \
   X(pfnDestroyRasterizerState, 14) \
   X(pfnCalcPrivateShaderSize, 15) \
   X(pfnCreateVertexShader, 16) \
   X(pfnCreatePixelShader, 17) \
   X(pfnCreateGeometryShader, 18) \
   X(pfnCreateComputeShader, 19) \
   X(pfnCalcPrivateGeometryShaderWithStreamOutput, 20) \
   X(pfnCreateGeometryShaderWithStreamOutput, 21) \
   X(pfnCalcPrivateTessellationShaderSize, 22) \
   X(pfnCreateHullShader, 23) \
   X(pfnCreateDomainShader, 24) \
   X(pfnDestroyShader, 25) \
   X(pfnCalcPrivateCommandQueueSize, 26) \
   X(pfnCreateCommandQueue, 27) \
   X(pfnDestroyCommandQueue, 28) \
   X(pfnCalcPrivateCommandPoolSize, 29) \
   X(pfnCreateCommandPool, 30) \
   X(pfnDestroyCommandPool, 31) \
   X(pfnResetCommandPool, 32) \
   X(pfnCalcPrivatePipelineStateSize, 33) \
   X(pfnCreatePipelineState, 34) \
   X(pfnDestroyPipelineState, 35) \
   X(pfnCalcPrivateCommandListSize, 36) \
   X(pfnCreateCommandList, 37) \
   X(pfnDestroyCommandList, 38) \
   X(pfnDestroyFence, 41) \
   X(pfnCalcPrivateDescriptorHeapSize, 42) \
   X(pfnCreateDescriptorHeap, 43) \
   X(pfnDestroyDescriptorHeap, 44) \
   X(pfnGetDescriptorSizeInBytes, 45) \
   X(pfnGetCPUDescriptorHandleForHeapStart, 46) \
   X(pfnGetGPUDescriptorHandleForHeapStart, 47) \
   X(pfnCreateShaderResourceView, 48) \
   X(pfnCreateConstantBufferView, 49) \
   X(pfnCreateSampler, 50) \
   X(pfnCreateUnorderedAccessView, 51) \
   X(pfnCreateRenderTargetView, 52) \
   X(pfnCreateDepthStencilView, 53) \
   X(pfnCalcPrivateRootSignatureSize, 54) \
   X(pfnCreateRootSignature, 55) \
   X(pfnDestroyRootSignature, 56) \
   X(pfnMapHeap, 57) \
   X(pfnUnmapHeap, 58) \
   X(pfnDestroyHeapAndResource, 61) \
   X(pfnMakeResident, 62) \
   X(pfnEvict, 63) \
   X(pfnCalcPrivateOpenedHeapAndResourceSizes, 64) \
   X(pfnOpenHeapAndResource, 65) \
   X(pfnCopyDescriptors, 66) \
   X(pfnCopyDescriptorsSimple, 67) \
   X(pfnCalcPrivateQueryHeapSize, 68) \
   X(pfnCreateQueryHeap, 69) \
   X(pfnDestroyQueryHeap, 70) \
   X(pfnCalcPrivateCommandSignatureSize, 71) \
   X(pfnCreateCommandSignature, 72) \
   X(pfnDestroyCommandSignature, 73) \
   X(pfnCheckResourceVirtualAddress, 74) \
   X(pfnCheckSubresourceInfo, 76) \
   X(pfnCheckExistingResourceAllocationInfo, 77) \
   X(pfnOfferResources, 78) \
   X(pfnReclaimResources, 79) \
   X(pfnGetImplicitPhysicalAdapterMask, 80) \
   X(pfnGetPresentPrivateDriverDataSize, 81) \
   X(pfnQueryNodeMap, 82) \
   X(pfnRetrieveShaderComment, 83) \
   X(pfnCheckResourceAllocationHandle, 84) \
   X(pfnCalcPrivatePipelineLibrarySize, 85) \
   X(pfnCreatePipelineLibrary, 86) \
   X(pfnDestroyPipelineLibrary, 87) \
   X(pfnAddPipelineStateToLibrary, 88) \
   X(pfnCalcSerializedLibrarySize, 89) \
   X(pfnSerializeLibrary, 90) \
   X(pfnGetDebugAllocationInfo, 91) \
   X(pfnCalcPrivateCommandRecorderSize, 92) \
   X(pfnCreateCommandRecorder, 93) \
   X(pfnDestroyCommandRecorder, 94) \
   X(pfnCommandRecorderSetCommandPoolAsTarget, 95) \
   X(pfnCalcPrivateSchedulingGroupSize, 96) \
   X(pfnCreateSchedulingGroup, 97) \
   X(pfnDestroySchedulingGroup, 98) \
   X(pfnEnumerateMetaCommands, 99) \
   X(pfnEnumerateMetaCommandParameters, 100) \
   X(pfnCalcPrivateMetaCommandSize, 101) \
   X(pfnCreateMetaCommand, 102) \
   X(pfnDestroyMetaCommand, 103) \
   X(pfnGetMetaCommandRequiredParameterInfo, 104) \
   X(pfnCalcPrivateStateObjectSize, 105) \
   X(pfnCreateStateObject, 106) \
   X(pfnDestroyStateObject, 107) \
   X(pfnGetRaytracingAccelerationStructurePrebuildInfo, 108) \
   X(pfnCheckDriverMatchingIdentifier, 109) \
   X(pfnGetShaderIdentifier, 110) \
   X(pfnGetShaderStackSize, 111) \
   X(pfnGetPipelineStackSize, 112) \
   X(pfnSetPipelineStackSize, 113) \
   X(pfnSetBackgroundProcessingMode, 114) \
   X(pfnCalcPrivateAddToStateObjectSize, 115) \
   X(pfnAddToStateObject, 116) \
   X(pfnCreateSamplerFeedbackUnorderedAccessView, 117) \
   X(pfnCreateAmplificationShader, 118) \
   X(pfnCreateMeshShader, 119) \
   X(pfnCalcPrivateMeshShaderSize, 120) \
   X(pfnImplicitShaderCacheControl, 121) \
   X(pfnGetProgramIdentifier, 122) \
   X(pfnGetWorkGraphMemoryRequirements, 123)
#define D3D12_DDI_DEVICE_CORE_0113_CHANGED(X) \
   X(pfnCalcPrivateFenceSize, 39) \
   X(pfnCreateFence, 40) \
   X(pfnCalcPrivateHeapAndResourceSizes, 59) \
   X(pfnCreateHeapAndResource, 60) \
   X(pfnCheckResourceAllocationInfo, 75)
#define D3D12_DDI_DEVICE_CORE_0113_NEW(X) \
   X(pfnGetTextureLayouts, 124) \
   X(pfnGetApplicationSpecificDriverState, 125) \
   X(pfnGetApplicationSpecificDriverBlobStatus, 126) \
   X(pfnGetApplicationSpecificDriverStateBlobSize, 127)

/* D3D12_DDI_DEVICE_CORE_0116：设备核心表，0116 版。同型、换型、新增三类按同一下标比较（成员名与函数指针
 * 类型名都相同是同型；成员名相同而类型名不同是换型；基表没有的下标
 * 是新增）。换型项由所在模块的入口装：设备核心表与视频表的入口名按
 * d3d12_ddi_<档>_<成员名> 约定，名单里有而入口没写时编译失败；命令列
 * 表 0114 版的入口由 d3d12_ddi_bypass.cpp 的函数模板按成员类型生成。 */
#define D3D12_DDI_DEVICE_CORE_0116_SAME(X) \
   X(pfnCheckFormatSupport, 0) \
   X(pfnCheckMultisampleQualityLevels, 1) \
   X(pfnGetMipPacking, 2) \
   X(pfnCalcPrivateElementLayoutSize, 3) \
   X(pfnCreateElementLayout, 4) \
   X(pfnDestroyElementLayout, 5) \
   X(pfnCalcPrivateBlendStateSize, 6) \
   X(pfnCreateBlendState, 7) \
   X(pfnDestroyBlendState, 8) \
   X(pfnCalcPrivateDepthStencilStateSize, 9) \
   X(pfnCreateDepthStencilState, 10) \
   X(pfnDestroyDepthStencilState, 11) \
   X(pfnCalcPrivateRasterizerStateSize, 12) \
   X(pfnCreateRasterizerState, 13) \
   X(pfnDestroyRasterizerState, 14) \
   X(pfnCalcPrivateShaderSize, 15) \
   X(pfnCreateVertexShader, 16) \
   X(pfnCreatePixelShader, 17) \
   X(pfnCreateGeometryShader, 18) \
   X(pfnCreateComputeShader, 19) \
   X(pfnCalcPrivateGeometryShaderWithStreamOutput, 20) \
   X(pfnCreateGeometryShaderWithStreamOutput, 21) \
   X(pfnCalcPrivateTessellationShaderSize, 22) \
   X(pfnCreateHullShader, 23) \
   X(pfnCreateDomainShader, 24) \
   X(pfnDestroyShader, 25) \
   X(pfnCalcPrivateCommandQueueSize, 26) \
   X(pfnCreateCommandQueue, 27) \
   X(pfnDestroyCommandQueue, 28) \
   X(pfnCalcPrivateCommandPoolSize, 29) \
   X(pfnCreateCommandPool, 30) \
   X(pfnDestroyCommandPool, 31) \
   X(pfnResetCommandPool, 32) \
   X(pfnCalcPrivatePipelineStateSize, 33) \
   X(pfnCreatePipelineState, 34) \
   X(pfnDestroyPipelineState, 35) \
   X(pfnCalcPrivateCommandListSize, 36) \
   X(pfnCreateCommandList, 37) \
   X(pfnDestroyCommandList, 38) \
   X(pfnDestroyFence, 41) \
   X(pfnCalcPrivateDescriptorHeapSize, 42) \
   X(pfnCreateDescriptorHeap, 43) \
   X(pfnDestroyDescriptorHeap, 44) \
   X(pfnGetDescriptorSizeInBytes, 45) \
   X(pfnGetCPUDescriptorHandleForHeapStart, 46) \
   X(pfnGetGPUDescriptorHandleForHeapStart, 47) \
   X(pfnCreateShaderResourceView, 48) \
   X(pfnCreateConstantBufferView, 49) \
   X(pfnCreateSampler, 50) \
   X(pfnCreateUnorderedAccessView, 51) \
   X(pfnCreateRenderTargetView, 52) \
   X(pfnCreateDepthStencilView, 53) \
   X(pfnCalcPrivateRootSignatureSize, 54) \
   X(pfnCreateRootSignature, 55) \
   X(pfnDestroyRootSignature, 56) \
   X(pfnMapHeap, 57) \
   X(pfnUnmapHeap, 58) \
   X(pfnDestroyHeapAndResource, 61) \
   X(pfnMakeResident, 62) \
   X(pfnEvict, 63) \
   X(pfnCalcPrivateOpenedHeapAndResourceSizes, 64) \
   X(pfnOpenHeapAndResource, 65) \
   X(pfnCopyDescriptors, 66) \
   X(pfnCopyDescriptorsSimple, 67) \
   X(pfnCalcPrivateQueryHeapSize, 68) \
   X(pfnCreateQueryHeap, 69) \
   X(pfnDestroyQueryHeap, 70) \
   X(pfnCalcPrivateCommandSignatureSize, 71) \
   X(pfnCreateCommandSignature, 72) \
   X(pfnDestroyCommandSignature, 73) \
   X(pfnCheckResourceVirtualAddress, 74) \
   X(pfnCheckSubresourceInfo, 76) \
   X(pfnCheckExistingResourceAllocationInfo, 77) \
   X(pfnOfferResources, 78) \
   X(pfnReclaimResources, 79) \
   X(pfnGetImplicitPhysicalAdapterMask, 80) \
   X(pfnGetPresentPrivateDriverDataSize, 81) \
   X(pfnQueryNodeMap, 82) \
   X(pfnRetrieveShaderComment, 83) \
   X(pfnCheckResourceAllocationHandle, 84) \
   X(pfnCalcPrivatePipelineLibrarySize, 85) \
   X(pfnCreatePipelineLibrary, 86) \
   X(pfnDestroyPipelineLibrary, 87) \
   X(pfnAddPipelineStateToLibrary, 88) \
   X(pfnCalcSerializedLibrarySize, 89) \
   X(pfnSerializeLibrary, 90) \
   X(pfnGetDebugAllocationInfo, 91) \
   X(pfnCalcPrivateCommandRecorderSize, 92) \
   X(pfnCreateCommandRecorder, 93) \
   X(pfnDestroyCommandRecorder, 94) \
   X(pfnCommandRecorderSetCommandPoolAsTarget, 95) \
   X(pfnCalcPrivateSchedulingGroupSize, 96) \
   X(pfnCreateSchedulingGroup, 97) \
   X(pfnDestroySchedulingGroup, 98) \
   X(pfnEnumerateMetaCommands, 99) \
   X(pfnEnumerateMetaCommandParameters, 100) \
   X(pfnCalcPrivateMetaCommandSize, 101) \
   X(pfnCreateMetaCommand, 102) \
   X(pfnDestroyMetaCommand, 103) \
   X(pfnGetMetaCommandRequiredParameterInfo, 104) \
   X(pfnCalcPrivateStateObjectSize, 105) \
   X(pfnCreateStateObject, 106) \
   X(pfnDestroyStateObject, 107) \
   X(pfnGetRaytracingAccelerationStructurePrebuildInfo, 108) \
   X(pfnCheckDriverMatchingIdentifier, 109) \
   X(pfnGetShaderIdentifier, 110) \
   X(pfnGetShaderStackSize, 111) \
   X(pfnGetPipelineStackSize, 112) \
   X(pfnSetPipelineStackSize, 113) \
   X(pfnSetBackgroundProcessingMode, 114) \
   X(pfnCalcPrivateAddToStateObjectSize, 115) \
   X(pfnAddToStateObject, 116) \
   X(pfnCreateSamplerFeedbackUnorderedAccessView, 117) \
   X(pfnCreateAmplificationShader, 118) \
   X(pfnCreateMeshShader, 119) \
   X(pfnCalcPrivateMeshShaderSize, 120) \
   X(pfnImplicitShaderCacheControl, 121) \
   X(pfnGetProgramIdentifier, 122) \
   X(pfnGetWorkGraphMemoryRequirements, 123)
#define D3D12_DDI_DEVICE_CORE_0116_CHANGED(X) \
   X(pfnCalcPrivateFenceSize, 39) \
   X(pfnCreateFence, 40) \
   X(pfnCalcPrivateHeapAndResourceSizes, 59) \
   X(pfnCreateHeapAndResource, 60) \
   X(pfnCheckResourceAllocationInfo, 75)
#define D3D12_DDI_DEVICE_CORE_0116_NEW(X) \
   X(pfnGetTextureLayouts, 124) \
   X(pfnGetApplicationSpecificDriverState, 125) \
   X(pfnGetApplicationSpecificDriverBlobStatus, 126) \
   X(pfnGetApplicationSpecificDriverStateBlobSize, 127)

/* D3D12_DDI_COMMAND_LIST_0114：命令列表表，0114 版。同型、换型、新增三类按同一下标比较（成员名与函数指针
 * 类型名都相同是同型；成员名相同而类型名不同是换型；基表没有的下标
 * 是新增）。换型项由所在模块的入口装：设备核心表与视频表的入口名按
 * d3d12_ddi_<档>_<成员名> 约定，名单里有而入口没写时编译失败；命令列
 * 表 0114 版的入口由 d3d12_ddi_bypass.cpp 的函数模板按成员类型生成。 */
#define D3D12_DDI_COMMAND_LIST_0114_SAME(X) \
   X(pfnCloseCommandList, 0) \
   X(pfnResetCommandList, 1) \
   X(pfnClearUnorderedAccessViewUint, 5) \
   X(pfnClearUnorderedAccessViewFloat, 6) \
   X(pfnClearRenderTargetView, 7) \
   X(pfnClearDepthStencilView, 8) \
   X(pfnDiscardResource, 9) \
   X(pfnCopyTextureRegion, 10) \
   X(pfnResourceCopy, 11) \
   X(pfnCopyTiles, 12) \
   X(pfnCopyBufferRegion, 13) \
   X(pfnResourceResolveSubresource, 14) \
   X(pfnExecuteBundle, 15) \
   X(pfnExecuteIndirect, 16) \
   X(pfnResourceBarrier, 17) \
   X(pfnBlt, 18) \
   X(pfnPresent, 19) \
   X(pfnBeginQuery, 20) \
   X(pfnEndQuery, 21) \
   X(pfnResolveQueryData, 22) \
   X(pfnSetPredication, 23) \
   X(pfnSetDescriptorHeaps, 30) \
   X(pfnSetMarker, 49) \
   X(pfnClearRootArguments, 50) \
   X(pfnAtomicCopyBufferRegion, 51) \
   X(pfnResourceResolveSubresourceRegion, 54) \
   X(pfnSetProtectedResourceSession, 55) \
   X(pfnWriteBufferImmediate, 56) \
   X(pfnInitializeMetaCommand, 58) \
   X(pfnExecuteMetaCommand, 59) \
   X(pfnBuildRaytracingAccelerationStructure, 60) \
   X(pfnEmitRaytracingAccelerationStructurePostbuildInfo, 61) \
   X(pfnCopyRaytracingAccelerationStructure, 62) \
   X(pfnRSSetShadingRateImage, 66) \
   X(pfnBarrier, 68) \
   X(pfnOmSetAlphaBlendFactor, 69)
#define D3D12_DDI_COMMAND_LIST_0114_CHANGED(X) \
   X(pfnDrawInstanced, 2) \
   X(pfnDrawIndexedInstanced, 3) \
   X(pfnDispatch, 4) \
   X(pfnIaSetTopology, 24) \
   X(pfnRsSetViewports, 25) \
   X(pfnRsSetScissorRects, 26) \
   X(pfnOmSetBlendFactor, 27) \
   X(pfnOmSetStencilRef, 28) \
   X(pfnSetPipelineState, 29) \
   X(pfnSetComputeRootSignature, 31) \
   X(pfnSetGraphicsRootSignature, 32) \
   X(pfnSetComputeRootDescriptorTable, 33) \
   X(pfnSetGraphicsRootDescriptorTable, 34) \
   X(pfnSetComputeRoot32BitConstant, 35) \
   X(pfnSetGraphicsRoot32BitConstant, 36) \
   X(pfnSetComputeRoot32BitConstants, 37) \
   X(pfnSetGraphicsRoot32BitConstants, 38) \
   X(pfnSetComputeRootConstantBufferView, 39) \
   X(pfnSetGraphicsRootConstantBufferView, 40) \
   X(pfnSetComputeRootShaderResourceView, 41) \
   X(pfnSetGraphicsRootShaderResourceView, 42) \
   X(pfnSetComputeRootUnorderedAccessView, 43) \
   X(pfnSetGraphicsRootUnorderedAccessView, 44) \
   X(pfnIASetIndexBuffer, 45) \
   X(pfnIASetVertexBuffers, 46) \
   X(pfnSOSetTargets, 47) \
   X(pfnOMSetRenderTargets, 48) \
   X(pfnOMSetDepthBounds, 52) \
   X(pfnSetSamplePositions, 53) \
   X(pfnSetViewInstanceMask, 57) \
   X(pfnSetPipelineState1, 63) \
   X(pfnDispatchRays, 64) \
   X(pfnRSSetShadingRate, 65) \
   X(pfnDispatchMesh, 67) \
   X(pfnOmSetFrontAndBackStencilRef, 70) \
   X(pfnRSSetDepthBias, 71) \
   X(pfnIASetIndexBufferStripCutValue, 72) \
   X(pfnSetProgram, 73) \
   X(pfnDispatchGraph, 74)
#define D3D12_DDI_COMMAND_LIST_0114_NEW(X)

/* D3D12_DDI_VIDEO_DEVICE_0110：设备视频表，0110 版。同型、换型、新增三类按同一下标比较（成员名与函数指针
 * 类型名都相同是同型；成员名相同而类型名不同是换型；基表没有的下标
 * 是新增）。换型项由所在模块的入口装：设备核心表与视频表的入口名按
 * d3d12_ddi_<档>_<成员名> 约定，名单里有而入口没写时编译失败；命令列
 * 表 0114 版的入口由 d3d12_ddi_bypass.cpp 的函数模板按成员类型生成。 */
#define D3D12_DDI_VIDEO_DEVICE_0110_SAME(X) \
   X(pfnGetCaps, 0) \
   X(pfnCalcPrivateVideoDecoderSize, 1) \
   X(pfnCreateVideoDecoder, 2) \
   X(pfnDestroyVideoDecoder, 3) \
   X(pfnCalcPrivateVideoDecoderHeapSize, 4) \
   X(pfnCreateVideoDecoderHeap, 5) \
   X(pfnDestroyVideoDecoderHeap, 6) \
   X(pfnDestroyVideoProcessor, 9) \
   X(pfnCalcPrivateVideoMotionEstimatorSize, 10) \
   X(pfnCreateVideoMotionEstimator, 11) \
   X(pfnDestroyVideoMotionEstimator, 12) \
   X(pfnCalcPrivateVideoMotionVectorHeapSize, 13) \
   X(pfnCreateVideoMotionVectorHeap, 14) \
   X(pfnDestroyVideoMotionVectorHeap, 15) \
   X(pfnCalcPrivateVideoExtensionCommandSize, 16) \
   X(pfnCreateVideoExtensionCommand, 17) \
   X(pfnDestroyVideoExtensionCommand, 18) \
   X(pfnExecuteDeviceVideoExtensionCommand, 19) \
   X(pfnCalcPrivateVideoEncoderSize, 20) \
   X(pfnCreateVideoEncoder, 21) \
   X(pfnDestroyVideoEncoder, 22) \
   X(pfnDestroyVideoEncoderHeap, 25)
#define D3D12_DDI_VIDEO_DEVICE_0110_CHANGED(X) \
   X(pfnCalcPrivateVideoProcessorSize, 7) \
   X(pfnCreateVideoProcessor, 8) \
   X(pfnCalcPrivateVideoEncoderHeapSize, 23) \
   X(pfnCreateVideoEncoderHeap, 24)
#define D3D12_DDI_VIDEO_DEVICE_0110_NEW(X)

/* D3D12_DDI_VIDEO_PROCESS_LIST_0106：视频处理命令列表表，0106 版。同型、换型、新增三类按同一下标比较（成员名与函数指针
 * 类型名都相同是同型；成员名相同而类型名不同是换型；基表没有的下标
 * 是新增）。换型项由所在模块的入口装：设备核心表与视频表的入口名按
 * d3d12_ddi_<档>_<成员名> 约定，名单里有而入口没写时编译失败；命令列
 * 表 0114 版的入口由 d3d12_ddi_bypass.cpp 的函数模板按成员类型生成。 */
#define D3D12_DDI_VIDEO_PROCESS_LIST_0106_SAME(X) \
   X(pfnCloseCommandList, 0) \
   X(pfnResetCommandList, 1) \
   X(pfnDiscardResource, 2) \
   X(pfnSetMarker, 3) \
   X(pfnSetPredication, 4) \
   X(pfnBeginQuery, 5) \
   X(pfnEndQuery, 6) \
   X(pfnResolveQueryData, 7) \
   X(pfnResourceBarrier, 8) \
   X(pfnSetProtectedResourceSession, 10) \
   X(pfnWriteBufferImmediate, 11) \
   X(pfnInitializeVideoExtensionCommand, 12) \
   X(pfnExecuteVideoExtensionCommand, 13) \
   X(pfnBarrier, 14)
#define D3D12_DDI_VIDEO_PROCESS_LIST_0106_CHANGED(X) \
   X(pfnProcessFrame, 9)
#define D3D12_DDI_VIDEO_PROCESS_LIST_0106_NEW(X)

/* D3D12_DDI_VIDEO_ENCODE_LIST_0103：视频编码命令列表表，0103 版。同型、换型、新增三类按同一下标比较（成员名与函数指针
 * 类型名都相同是同型；成员名相同而类型名不同是换型；基表没有的下标
 * 是新增）。换型项由所在模块的入口装：设备核心表与视频表的入口名按
 * d3d12_ddi_<档>_<成员名> 约定，名单里有而入口没写时编译失败；命令列
 * 表 0114 版的入口由 d3d12_ddi_bypass.cpp 的函数模板按成员类型生成。 */
#define D3D12_DDI_VIDEO_ENCODE_LIST_0103_SAME(X) \
   X(pfnCloseCommandList, 0) \
   X(pfnResetCommandList, 1) \
   X(pfnDiscardResource, 2) \
   X(pfnSetMarker, 3) \
   X(pfnSetPredication, 4) \
   X(pfnBeginQuery, 5) \
   X(pfnEndQuery, 6) \
   X(pfnResolveQueryData, 7) \
   X(pfnResourceBarrier, 8) \
   X(pfnEstimateMotion, 9) \
   X(pfnSetProtectedResourceSession, 10) \
   X(pfnWriteBufferImmediate, 11) \
   X(pfnResolveVideoMotionVectorHeap, 12) \
   X(pfnInitializeVideoExtensionCommand, 13) \
   X(pfnExecuteVideoExtensionCommand, 14) \
   X(pfnBarrier, 17)
#define D3D12_DDI_VIDEO_ENCODE_LIST_0103_CHANGED(X) \
   X(pfnResolveEncoderOutputMetadata, 15) \
   X(pfnEncodeFrame, 16)
#define D3D12_DDI_VIDEO_ENCODE_LIST_0103_NEW(X) \
   X(pfnResolveInputParamLayout, 18)

#define D3D12_DDI_VIDEO_PERMANENT_STUBS(X) \
   X(D3D12_DDI_VIDEO_DEVICE, pfnCalcPrivateVideoMotionEstimatorSize) \
   X(D3D12_DDI_VIDEO_DEVICE, pfnCreateVideoMotionEstimator) \
   X(D3D12_DDI_VIDEO_DEVICE, pfnDestroyVideoMotionEstimator) \
   X(D3D12_DDI_VIDEO_DEVICE, pfnCalcPrivateVideoMotionVectorHeapSize) \
   X(D3D12_DDI_VIDEO_DEVICE, pfnCreateVideoMotionVectorHeap) \
   X(D3D12_DDI_VIDEO_DEVICE, pfnDestroyVideoMotionVectorHeap) \
   X(D3D12_DDI_VIDEO_DEVICE, pfnCalcPrivateVideoExtensionCommandSize) \
   X(D3D12_DDI_VIDEO_DEVICE, pfnCreateVideoExtensionCommand) \
   X(D3D12_DDI_VIDEO_DEVICE, pfnDestroyVideoExtensionCommand) \
   X(D3D12_DDI_VIDEO_DEVICE, pfnExecuteDeviceVideoExtensionCommand) \
   X(D3D12_DDI_VIDEO_DECODE_LIST, pfnSetProtectedResourceSession) \
   X(D3D12_DDI_VIDEO_DECODE_LIST, pfnInitializeVideoExtensionCommand) \
   X(D3D12_DDI_VIDEO_DECODE_LIST, pfnExecuteVideoExtensionCommand) \
   X(D3D12_DDI_VIDEO_PROCESS_LIST, pfnSetProtectedResourceSession) \
   X(D3D12_DDI_VIDEO_PROCESS_LIST, pfnInitializeVideoExtensionCommand) \
   X(D3D12_DDI_VIDEO_PROCESS_LIST, pfnExecuteVideoExtensionCommand) \
   X(D3D12_DDI_VIDEO_ENCODE_LIST, pfnEstimateMotion) \
   X(D3D12_DDI_VIDEO_ENCODE_LIST, pfnSetProtectedResourceSession) \
   X(D3D12_DDI_VIDEO_ENCODE_LIST, pfnResolveVideoMotionVectorHeap) \
   X(D3D12_DDI_VIDEO_ENCODE_LIST, pfnInitializeVideoExtensionCommand) \
   X(D3D12_DDI_VIDEO_ENCODE_LIST, pfnExecuteVideoExtensionCommand)

#define D3D12_DDI_VIDEO_PERMANENT_STUB_COUNT 21

#endif /* D3D12_DDI_MEMBERS_H */
