if (CMAKE_SYSTEM_NAME STREQUAL "Emscripten")
  set(_vtk_test_cxx_wasm_enabled_in_browser ON)
endif ()
list(APPEND VTK::RenderingWebGPU_ARGS
  --vtk-factory-prefer RenderingBackend=WebGPU)
set(TestSurfaceBoundaryEdgesFolded_ARGS --folded)
set(TestSurfaceBoundaryEdgesFallback_ARGS --fallback)
set(TestSurfaceBoundaryEdgesBindings_ARGS --bindings)
set(TestSurfaceBoundaryEdgesBindingRecovery_ARGS --binding-recovery)
set(TestSurfaceBoundaryEdgesStrips_ARGS --strips)
# (vtk/vtk#19322): Add baselines for these unit tests
vtk_add_test_cxx(vtkRenderingWebGPUCxxTests tests
  TestClippingPlaneRemoval.cxx,NO_DATA,NO_VALID
  TestFXAA.cxx,NO_DATA,NO_VALID
  TestSurfaceBoundaryEdges.cxx,NO_DATA,NO_SERDES
  TestSurfaceBoundaryEdgesFolded,TestSurfaceBoundaryEdges.cxx,NO_DATA,NO_SERDES
  TestSurfaceBoundaryEdgesFallback,TestSurfaceBoundaryEdges.cxx,NO_DATA,NO_SERDES
  TestSurfaceBoundaryEdgesBindings,TestSurfaceBoundaryEdges.cxx,NO_DATA,NO_SERDES
  TestSurfaceBoundaryEdgesBindingRecovery,TestSurfaceBoundaryEdges.cxx,NO_DATA,NO_SERDES
  TestSurfaceBoundaryEdgesStrips,TestSurfaceBoundaryEdges.cxx,NO_DATA,NO_SERDES,NO_VALID
  TestClippingPlanesUpdate.cxx,NO_DATA,NO_VALID
  TestComputeDoublePipelineRenderBuffer.cxx,NO_DATA
  TestDeepFramebufferCapacity.cxx,NO_DATA,NO_SERDES
  TestDeepFramebufferTraversalLimit.cxx,NO_DATA,NO_VALID
  TestDeepFramebufferImageBasedLighting.cxx,NO_DATA,NO_VALID
  TestDeepFramebufferManyLayers.cxx,NO_DATA,NO_VALID
  TestDeepFramebufferMappers.cxx,NO_DATA,NO_VALID
  TestDeepFramebufferOpaqueOcclusion.cxx,NO_DATA,NO_VALID
  TestDeepFramebufferPicking.cxx,NO_DATA,NO_VALID
  TestDeepFramebufferRenderPasses.cxx,NO_DATA,NO_VALID
  TestDeepFramebufferSelection.cxx,NO_DATA,NO_VALID
  TestDeepFramebufferTransparency.cxx,NO_DATA,NO_VALID
  TestComputeFrustumCulling.cxx,NO_DATA,NO_VALID
  TestSelectorPointsThenCells.cxx,NO_DATA,NO_VALID
  TestSelectorPropIds.cxx,NO_DATA,NO_VALID
  TestComputeAMR3DVolume.cxx
  TestSharedCompositeMapperSelection.cxx,NO_DATA,NO_VALID
  TestShadowMapResources.cxx,NO_DATA,NO_SERDES,NO_VALID
  TestShadowMaps.cxx,NO_DATA,NO_VALID
  TestSharedMapperPipelines.cxx,NO_DATA,NO_VALID
  TestShaderCompilationMessages.cxx,NO_DATA,NO_VALID,WASM_ALLOW_ERROR_OUTPUT
  TestComputeHTG3DVolumeInterface.cxx
  TestComputeHTGVolume.cxx,NO_DATA,NO_SERDES
  TestComputeOcclusionCulling.cxx,NO_DATA,NO_VALID
  TestComputeOcclusionCullingResize.cxx,NO_DATA,NO_VALID
  TestComputeOcclusionCullingSkyboxBlur.cxx,NO_DATA,NO_VALID
  TestComputeOcclusionCullingSSAO.cxx,NO_DATA,NO_VALID
  TestComputeOcclusionCullingToneMapping.cxx,NO_DATA,NO_VALID
  TestComputeModifyPointColors.cxx,NO_DATA,NO_SERDES
  TestComputeModifyCellColors.cxx,NO_DATA,NO_SERDES
  TestComputePass.cxx,NO_DATA,NO_VALID
  TestComputePassChained.cxx,NO_DATA,NO_VALID
  TestComputePassUniform.cxx,NO_DATA,NO_VALID
  TestComputePipelineRelease.cxx,NO_DATA,NO_VALID
  TestComputePointCloudMapper.cxx,NO_DATA,NO_SERDES
  TestComputePointCloudMapperColors.cxx,NO_DATA,NO_SERDES
  TestComputePointCloudMapperDepth.cxx,NO_DATA,NO_SERDES
  TestComputePointCloudMapperGeometry.cxx,NO_DATA,NO_SERDES
  TestComputePointCloudMapperResize.cxx,NO_DATA,NO_SERDES
  TestComputeTexture.cxx,NO_DATA,NO_VALID
  TestEdgeFlagsTriangleStrips.cxx,NO_DATA,NO_VALID
  TestTriangleEdgeFlagsCoincidentPoints.cxx,NO_DATA,NO_VALID
  TestEdgeFlagsTopologyCache.cxx,NO_DATA,NO_VALID
  TestEdgeTubeShading.cxx,NO_DATA,NO_VALID
  TestFastCellToGraphicsPrimitiveConversion.cxx,NO_DATA,NO_VALID
  TestHardwareWindowOwnership.cxx,NO_DATA,NO_VALID
  TestRenderBundleReuse.cxx,NO_DATA,NO_VALID
  TestIndexedTriangles.cxx,NO_DATA,NO_VALID
  TestConditionalFragmentDepth.cxx,NO_DATA,NO_VALID
  TestCoordinateShift.cxx,NO_DATA,NO_VALID
  TestLowPowerRenderWindow.cxx,NO_DATA,NO_SERDES
  TestPBRDebugView.cxx,NO_DATA,NO_VALID
  TestPolygonCellIdOffset.cxx,NO_DATA,NO_VALID
  TestPBRDumpTextures.cxx,NO_DATA,NO_VALID
  TestReportWebGPUCapabilities.cxx,NO_DATA,NO_VALID
  TestRenderWindowChangeDeviceLater.cxx,NO_DATA,NO_SERDES
  TestStereoCompositorModes.cxx,NO_DATA,NO_VALID
  TestStereoEyeCompletion.cxx,NO_DATA,NO_VALID
  TestWebGPUTextureDataUpdates.cxx,NO_DATA,NO_VALID
  TestWebGPUUniforms.cxx,NO_DATA,NO_VALID
  TestWebGPUContextDevice2DLines.cxx
  TestWebGPUContextDevice2DPolygons.cxx
  TestWebGPUContextDevice2DSprites.cxx
  TestWebGPUContextDevice2DText.cxx
  TestWebGPUContext2D.cxx,NO_DATA,NO_VALID
  TestWebGPUPolyDataMapper2DLines.cxx,NO_DATA,NO_VALID
  TestWebGPUShadowMapPassOtherRenderer.cxx,NO_DATA,NO_VALID,NO_SERDES
  TestSSAOPassContextOverlay.cxx,NO_DATA,NO_VALID
  TestToneMappingSSAAPass.cxx,NO_DATA,NO_VALID
  TestTriangleStrips.cxx,NO_SERDES
  TestRenderWindowResize.cxx,NO_DATA,NO_VALID)

if (NOT CMAKE_SYSTEM_NAME STREQUAL "Emscripten")
  # A browser always renders into its canvas, so there is no window to do without there.
  vtk_add_test_cxx(vtkRenderingWebGPUCxxTests tests
    TestWebGPUHiddenWindow.cxx,NO_DATA,NO_VALID
    TestWebGPUImpostorRendering.cxx,NO_DATA,NO_VALID
    TestWebGPUContextDevice2DImages.cxx
    TestWebGPUOffScreenRendering.cxx,NO_DATA,NO_VALID
    TestMirroredFaceNormals.cxx,NO_DATA,NO_VALID
    TestSlangComputePass.cxx,NO_DATA,NO_VALID
    TestSlangGlobalSwitch.cxx,NO_DATA,NO_VALID
    TestSlangSurfaceShading.cxx,NO_DATA,NO_VALID
    TestSlangSurfaceShadingCustomization.cxx,NO_DATA,NO_VALID
    TestSlangSurfaceShadingParity.cxx,NO_DATA,NO_VALID
    TestSlangMapperParity.cxx,NO_DATA,NO_VALID
    TestSlangMapperSelection.cxx,NO_DATA,NO_VALID
    TestSlangPassParity.cxx,NO_DATA,NO_VALID
    TestSlangShadows.cxx,NO_DATA,NO_VALID
    TestSlangSurfaceShadingTexture.cxx,NO_DATA,NO_VALID
    TestSlangShaderTools.cxx,NO_DATA,NO_VALID
    TestSlangStorageBuffers.cxx,NO_DATA,NO_VALID
    TestSlangInstances.cxx,NO_DATA,NO_VALID
    TestSlangComputedBuffers.cxx,NO_DATA,NO_VALID
    TestSlangInteractiveUniforms.cxx,NO_DATA,NO_VALID
    TestWebGPUSurfaceLIC.cxx,NO_DATA,NO_VALID)
endif ()

# Shared memory is imported through a Dawn extension. The tests skip themselves
# unless VTK was built with VTK_USE_DAWN_WEBGPU and runs on Dawn.
set(shared_texture_test_libraries)
if (APPLE)
  vtk_add_test_cxx(vtkRenderingWebGPUCxxTests tests
    TestWebGPUSharedTextureIOSurface.cxx,NO_DATA,NO_VALID,NO_SERDES)
  list(APPEND shared_texture_test_libraries
    "-framework CoreFoundation"
    "-framework IOSurface")
elseif (WIN32)
  vtk_add_test_cxx(vtkRenderingWebGPUCxxTests tests
    TestWebGPUSharedTextureDXGI.cxx,NO_DATA,NO_VALID,NO_SERDES)
  list(APPEND shared_texture_test_libraries
    d3d11
    dxgi)
endif ()

vtk_add_test_cxx(vtkRenderingWebGPUCxxTests tests
  --verify
  TestComputeTriangulationVerifyPointIds,TestComputeTriangulation.cxx,NO_DATA,NO_VALID)

if (NOT CMAKE_SYSTEM_NAME STREQUAL "Emscripten" AND TARGET VTK::RenderingOpenGL2)
  vtk_add_test_cxx(vtkRenderingWebGPUCxxTests tests
    TestFXAAParity.cxx,NO_DATA,NO_VALID)
endif ()

vtk_test_cxx_executable(vtkRenderingWebGPUCxxTests tests)
# Some tests include private headers of the module, which an installed VTK does not have.
target_include_directories(vtkRenderingWebGPUCxxTests
  PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/../..")

target_link_libraries(vtkRenderingWebGPUCxxTests
  PRIVATE
    ${shared_texture_test_libraries})

set_property(TEST
  VTK::RenderingWebGPUCxx-TestComputeOcclusionCullingSkyboxBlur
  VTK::RenderingWebGPUCxx-TestComputeOcclusionCullingSSAO
  VTK::RenderingWebGPUCxx-TestSurfaceBoundaryEdges
  VTK::RenderingWebGPUCxx-TestSurfaceBoundaryEdgesFolded
  VTK::RenderingWebGPUCxx-TestSurfaceBoundaryEdgesFallback
  VTK::RenderingWebGPUCxx-TestSurfaceBoundaryEdgesBindings
  VTK::RenderingWebGPUCxx-TestSurfaceBoundaryEdgesBindingRecovery
  VTK::RenderingWebGPUCxx-TestSurfaceBoundaryEdgesStrips
  VTK::RenderingWebGPUCxx-TestClippingPlanesUpdate
  VTK::RenderingWebGPUCxx-TestCoordinateShift
  VTK::RenderingWebGPUCxx-TestDeepFramebufferImageBasedLighting
  VTK::RenderingWebGPUCxx-TestDeepFramebufferOpaqueOcclusion
  VTK::RenderingWebGPUCxx-TestDeepFramebufferRenderPasses
  VTK::RenderingWebGPUCxx-TestEdgeFlagsTriangleStrips
  VTK::RenderingWebGPUCxx-TestTriangleEdgeFlagsCoincidentPoints
  VTK::RenderingWebGPUCxx-TestEdgeFlagsTopologyCache
  VTK::RenderingWebGPUCxx-TestEdgeTubeShading
  VTK::RenderingWebGPUCxx-TestShadowMaps
  VTK::RenderingWebGPUCxx-TestSSAOPassContextOverlay
  VTK::RenderingWebGPUCxx-TestToneMappingSSAAPass
  VTK::RenderingWebGPUCxx-TestTriangleStrips
  VTK::RenderingWebGPUCxx-TestStereoCompositorModes
  VTK::RenderingWebGPUCxx-TestStereoEyeCompletion
  APPEND PROPERTY FAIL_REGULAR_EXPRESSION "Validation error")

# The test compiles a broken shader on purpose and checks the error it logs.
set_tests_properties(VTK::RenderingWebGPUCxx-TestShaderCompilationMessages
  PROPERTIES FAIL_REGULAR_EXPRESSION "")

if (NOT CMAKE_SYSTEM_NAME STREQUAL "Emscripten" AND TARGET VTK::RenderingOpenGL2)
  target_link_libraries(vtkRenderingWebGPUCxxTests PRIVATE VTK::RenderingOpenGL2)
endif ()

# The tests call wgpu* directly, so they take the same redirect as the module.
if (NOT CMAKE_SYSTEM_NAME STREQUAL "Emscripten")
  set(_vtk_webgpu_dispatch_header
    "${CMAKE_CURRENT_SOURCE_DIR}/../../Private/vtkWebGPUProcDispatch.h")
  if (MSVC)
    target_compile_options(vtkRenderingWebGPUCxxTests
      PRIVATE "/FI${_vtk_webgpu_dispatch_header}")
  else ()
    target_compile_options(vtkRenderingWebGPUCxxTests
      PRIVATE "-include${_vtk_webgpu_dispatch_header}")
  endif ()
endif ()

if (CMAKE_SYSTEM_NAME STREQUAL "Emscripten")
  # Enable JSPI for webgpu async API
  target_link_options(vtkRenderingWebGPUCxxTests
    PRIVATE
      "-Wno-experimental"
      "-sJSPI=1"
      "-sJSPI_EXPORTS=['__wasm_call_ctors']")
  if (VTK_WEBASSEMBLY_THREADS)
    # Proxy to pthreads is required to ensure threads can be created asynchronously.
    target_link_options(vtkRenderingWebGPUCxxTests
      PRIVATE
        "-sPROXY_TO_PTHREAD=1")
  endif ()
endif ()
