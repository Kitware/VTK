vtk_module_test_data(
  Data/GaussianSplatting/bonsai_small.ply
  Data/pen_1.cur
  Data/pen_1.xcursor
  Data/overlap_faces.vtm
  Data/overlap_faces/overlap_faces_0_0.vtp
  Data/overlap_faces/overlap_faces_1_0.vtp
  Data/overlap_faces/overlap_faces_2_0.vtp
  )

if (CMAKE_SYSTEM_NAME STREQUAL "Emscripten")
  set(_vtk_test_cxx_wasm_enabled_in_browser ON)
endif ()
vtk_add_test_cxx(vtkRenderingOpenGL2CxxTests tests
  TestArrayTextureBufferCacheGrowth.cxx,NO_DATA,NO_VALID,NO_SERDES
  TestArrayTextureBufferCachePurge.cxx,NO_DATA,NO_VALID,NO_SERDES
  TestArrayTextureBufferCacheSharing.cxx,NO_DATA,NO_VALID,NO_SERDES
  TestArrayTextureBufferPartialUpload.cxx,NO_DATA,NO_VALID,NO_SERDES
  TestBatchOrderRendering.cxx
  TestBlockVisibility.cxx
  TestBlurAndSobelPasses.cxx
  TestCameraShiftScale.cxx,NO_DATA
  TestCoincidentFloor.cxx
  TestCompositeDataOverlappingCells.cxx,
  TestCompositeDataPointGaussian.cxx,NO_DATA
  TestCompositeDataPointGaussianSelection.cxx,NO_DATA
  TestComputeShader.cxx,NO_DATA,NO_VALID,NO_OUTPUT
  TestCubeMap.cxx
  TestCubeMap2.cxx
  TestCubeMapRerender.cxx
  TestCustomCursorShape.cxx,NO_VALID
  TestDepthOfFieldPass.cxx
  TestDepthPeelingOcclusionQuery.cxx
  TestDepthPeelingOwnOpaqueZTexture.cxx,NO_DATA,NO_VALID
  TestDepthPeelingPass.cxx
  TestDepthPeelingPassViewport.cxx
  TestDirectSelectionRendering.cxx
  TestEDLPass.cxx
  TestEquirectangularToCubeMap.cxx
  TestFXAAFilter.cxx
  TestFXAAPass.cxx
  TestFXAAWithEDLPass.cxx
  TestFlipRenderFramebuffer.cxx
  TestFloor.cxx,LOOSE_VALID
  TestFluidMapper.cxx
  TestFramebufferHDR.cxx,NO_SERDES
  TestFramebufferPass.cxx
  TestGaussianBlurPass.cxx
  TestGaussianBlurPassMultisampling.cxx,NO_DATA,NO_VALID
  TestGlyph3DMapperCellPicking.cxx
  TestGlyph3DMapperCulling.cxx
  TestGlyph3DMapperEdges.cxx
  TestGlyph3DMapperLines.cxx,NO_DATA
  TestGlyph3DMapperPickability.cxx,NO_DATA
  TestGlyph3DMapperTreeIndexingCompositeGlyphs.cxx,NO_DATA
  TestHiddenLineRemovalPass.cxx
  TestIndexBufferObjectTriangulation.cxx,NO_DATA,NO_VALID,NO_OUTPUT
  TestLightingMapLuminancePass.cxx
  TestLightingMapNormalsPass.cxx
  TestLowMemMapAttributes.cxx,NO_SERDES
  TestMultiTexturing.cxx,NO_SERDES
  TestMultiTexturingInterpolateScalars.cxx
  TestNormalMapping.cxx
  TestNormalMappingWithEdges.cxx
  TestOffscreenRenderingResize.cxx
  TestOpenGLFXAAFilter.cxx,NO_DATA,NO_VALID,NO_OUTPUT,NO_SERDES
  TestOpenGLShadowMapPassOtherRenderer.cxx,NO_DATA,NO_VALID,NO_SERDES
  TestOpenGLShadowMapPassSubclass.cxx,NO_DATA,NO_VALID,NO_SERDES
  TestOutlineGlowPass.cxx
  TestOrderIndependentTranslucentPass.cxx
  TestPanoramicProjectionPass.cxx,NO_DATA
  TestPointFillPass.cxx

  TestPointGaussianMapper.cxx
  TestPointGaussianMapperAnisotropic.cxx
  TestPointGaussianMapperInstancedDepthSorting.cxx,NO_DATA,NO_VALID,NO_SERDES
  TestPointGaussianMapperOpacity.cxx
  TestPointGaussianMapperPLYInput.cxx,NO_DATA,NO_VALID,NO_SERDES
  TestPointGaussianMapperSphericalHarmonics.cxx,NO_DATA,NO_VALID,NO_SERDES
  TestPointGaussianSelection.cxx,NO_DATA
  TestProgramPointSize.cxx
  TestPropPicker2Renderers.cxx,NO_DATA
  TestRemoveActorNonCurrentContext.cxx
  TestRenderPassChangeLights.cxx,NO_DATA,NO_SERDES
  TestRenderToImage.cxx
  TestSetZBuffer.cxx,NO_SERDES
  TestShadowMapBakerPass.cxx,NO_SERDES
  TestShadowMapPass.cxx
  TestShadowMapPassPrimitives.cxx
  TestSharedRenderWindow.cxx,NO_SERDES
  TestSimpleMotionBlur.cxx,NO_SERDES
  TestSkyboxBlurWithRenderPasses.cxx,NO_VALID
  TestSkyboxNoBlur.cxx
  TestSobelGradientMagnitudePass.cxx
  TestSphereMap.cxx
  TestSphereMapper.cxx
  TestSphereMapperBesideCamera.cxx
  TestSphereMapperSelection.cxx,NO_DATA,NO_VALID,NO_SERDES
  TestSphereMapperTranslucent.cxx
  TestSpherePoints.cxx
  TestSphereVertex.cxx
  TestSRGB.cxx
  TestSSAAPassDepthRestore.cxx
  TestSSAAPassChangeRenderers.cxx,NO_VALID
  TestSSAAPassMultiViewports.cxx
  TestSSAAPassMultiViewportGetZ.cxx,NO_DATA,NO_VALID
  TestSSAOPass.cxx
  TestSSAOPassMultiViewports.cxx
  TestStereoLeftEyeAfterMono.cxx,NO_DATA,NO_VALID
  TestSSAOPassWithRenderer.cxx
  TestStencilMaskPass.cxx
  TestSurfaceInterpolationSwitch.cxx
  TestTessellationShader.cxx,NO_DATA,NO_SERDES
  TestTexture16Bits.cxx,NO_DATA
  TestTexture32Bits.cxx,NO_DATA
  TestTextureBufferEmulation.cxx,NO_DATA,NO_VALID,NO_OUTPUT
  TestTextureInterpolateScalars.cxx
  TestUserShader.cxx
  TestUserShader2.cxx,NO_SERDES
  TestUserShader2D.cxx,NO_DATA,NO_SERDES
  TestValuePassFloatingPoint.cxx
  TestValuePassFloatingPoint2.cxx
  TestVBOPLYMapper.cxx
  TestVBOPointsLines.cxx
  TestWindowBlits.cxx,NO_SERDES
  TestWindowDPI.cxx,NO_DATA,NO_VALID,NO_OUTPUT
  UnitTestOpenGLUniforms.cxx,NO_DATA,NO_VALID,NO_OUTPUT
  )

# Compare sorted PLY rendering with SH in both rendering paths. The default
# PLY case separately checks rendering without higher-order SH or sorting.
# The non-instanced path uses geometry shaders, which are unavailable on
# OpenGL ES/WebGL2.
if (NOT VTK_OPENGL_USE_GLES)
  vtk_add_test_cxx(vtkRenderingOpenGL2CxxTests tests
    TestPointGaussianMapperPLY.cxx)
  vtk_add_test_cxx(vtkRenderingOpenGL2CxxTests tests
    TestPointGaussianMapperPLYSphericalHarmonics,TestPointGaussianMapperPLY.cxx
    --sh --depth-sorting)
endif ()
vtk_add_test_cxx(vtkRenderingOpenGL2CxxTests tests
  TestPointGaussianMapperPLYInstancingDepthSorting,TestPointGaussianMapperPLY.cxx,NO_VALID,NO_SERDES
  --instancing --sh --depth-sorting
  -V "DATA{../Data/Baseline/TestPointGaussianMapperPLYSphericalHarmonics.png}")

# Reuse the selection baselines to check the instanced geometry path.
vtk_add_test_cxx(vtkRenderingOpenGL2CxxTests tests
  TestPointGaussianSelectionInstanced,TestPointGaussianSelection.cxx,NO_DATA,NO_VALID,NO_SERDES
  --instancing -V "DATA{../Data/Baseline/TestPointGaussianSelection.png}")
vtk_add_test_cxx(vtkRenderingOpenGL2CxxTests tests
  TestCompositeDataPointGaussianSelectionInstanced,TestCompositeDataPointGaussianSelection.cxx,NO_DATA,NO_VALID,NO_SERDES
  --instancing -V "DATA{../Data/Baseline/TestCompositeDataPointGaussianSelection.png}")

# Allow local customization of timeout for this test.
if(NOT VTK_TEST_TIMEOUT_TestFramebufferHDR)
  set(VTK_TEST_TIMEOUT_TestFramebufferHDR 300)
endif()
set_tests_properties(VTK::RenderingOpenGL2Cxx-TestFramebufferHDR
  PROPERTIES TIMEOUT ${VTK_TEST_TIMEOUT_TestFramebufferHDR})

if (NOT VTK_OPENGL_USE_GLES)
  # This test requires geometry shaders and GPU buffer readback, unavailable in WebGL.
  vtk_add_test_cxx(vtkRenderingOpenGL2CxxTests tests
    TestPointGaussianMapperDepthSorting.cxx,NO_DATA,NO_VALID,NO_SERDES)
  # vtkFastLabeledDataMapper needs geometry shaders and GLES does not have them.
  vtk_add_test_cxx(vtkRenderingOpenGL2CxxTests tests
    TestLabeledDataMappers.cxx,NO_SERDES)
  # This test selects cells with vtkOpenGLPolyDataMapper, which reads gl_PrimitiveID in the
  # fragment shader. GLES does not have it, and VTK uses the low memory mapper there.
  vtk_add_test_cxx(vtkRenderingOpenGL2CxxTests tests
    TestPolyDataMapperOriginalIdArrays.cxx,NO_DATA,NO_VALID,NO_SERDES)
endif ()

if (VTK_USE_WIN32_OPENGL)
  vtk_add_test_cxx(vtkRenderingOpenGL2CxxTests tests
    TestWin32OpenGLDXRenderWindow.cxx,NO_SERDES)
endif ()

if (VTK_OPENGL_HAS_EGL AND NOT WIN32)
  vtk_add_test_cxx(vtkRenderingOpenGL2CxxTests tests
    TestEGLRenderWindowResize.cxx)
endif ()

vtk_test_cxx_executable(vtkRenderingOpenGL2CxxTests tests
  DISABLE_FLOATING_POINT_EXCEPTIONS
  RENDERING_FACTORY
  )

if (VTK_USE_WIN32_OPENGL)
  # TestWin32OpenGLDXRenderWindow requires DirectX
  find_package(DirectX REQUIRED)
  target_link_libraries(vtkRenderingOpenGL2CxxTests PRIVATE DirectX::d3d11 DirectX::dxgi)
endif ()

if (CMAKE_SYSTEM_NAME STREQUAL "Emscripten")
  if (VTK_WEBASSEMBLY_THREADS)
    # Proxy to pthreads is required to ensure threads can be created asynchronously.
    target_link_options(vtkRenderingOpenGL2CxxTests
      PRIVATE
        "-sPROXY_TO_PTHREAD=1")
  endif ()
endif ()
