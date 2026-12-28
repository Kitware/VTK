# Dawn is found only to decide whether its extensions may be declared. No
# implementation is linked; the wgpu* entry points resolve at runtime.
#
# VTK_USE_DAWN_WEBGPU comes from the top-level CMakeLists and says what the user
# asked for. Discovery must not decide it: a Dawn that merely happens to be
# installed would otherwise change what this module declares, so the same source
# would build differently on two machines. Asking for Dawn and not having it is
# an error rather than a quietly reduced feature set.
if(VTK_USE_DAWN_WEBGPU)
  vtk_module_find_package(PACKAGE Dawn PRIVATE)

  # VTK declares the Dawn extensions it uses itself, and Dawn changes their
  # values between releases. Compare them with this Dawn's own declarations.
  # A static Dawn links Threads::Threads, which the module looks for later on
  # anyway; the check needs it first.
  find_package(Threads REQUIRED)
  set(_vtk_webgpu_try_compile_target_type "${CMAKE_TRY_COMPILE_TARGET_TYPE}")
  set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
  try_compile(_vtk_webgpu_dawn_extensions_match
    "${CMAKE_CURRENT_BINARY_DIR}/CMakeFiles/vtkWebGPUDawnExtensionsCheck"
    SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/Private/vtkWebGPUDawnExtensionsCheck.cxx"
    CMAKE_FLAGS "-DINCLUDE_DIRECTORIES=${CMAKE_CURRENT_SOURCE_DIR}/Private"
    LINK_LIBRARIES dawn::webgpu_dawn
    CXX_STANDARD 17
    OUTPUT_VARIABLE _vtk_webgpu_dawn_extensions_output)
  set(CMAKE_TRY_COMPILE_TARGET_TYPE "${_vtk_webgpu_try_compile_target_type}")
  if(NOT _vtk_webgpu_dawn_extensions_match)
    message(FATAL_ERROR
      "VTK's declarations of the Dawn extensions it uses "
      "(Rendering/WebGPU/Private/vtkWebGPUDawnExtensions.h) do not match those "
      "of the Dawn found at ${Dawn_DIR}; Dawn changes them between releases. "
      "Use a Dawn release that matches, such as the one VTK's CI uses "
      "(.gitlab/ci/download_dawn.cmake), or update the declarations.\n"
      "${_vtk_webgpu_dawn_extensions_output}")
  endif()
endif()

set(classes
  vtkWebGPUActor
  vtkWebGPUSurfaceLIC
  vtkWebGPUBatchedLabeledDataMapper
  vtkWebGPUBatchedPolyDataMapper
  vtkWebGPUCamera
  vtkWebGPUCameraPass
  vtkWebGPUClearRGBPass
  vtkWebGPUCellToPrimitiveConverter
  vtkWebGPUCommandEncoderDebugGroup
  vtkWebGPUCompositePolyDataMapperDelegator
  vtkWebGPUComputeBuffer
  vtkWebGPUComputeFrustumCuller
  vtkWebGPUComputeOcclusionCuller
  vtkWebGPUComputePass
  vtkWebGPUComputePipeline
  vtkWebGPUComputePointCloudMapper
  vtkWebGPUAMRMapper
  vtkWebGPUComputeRenderBuffer
  vtkWebGPUComputeRenderTexture
  vtkWebGPUComputeTexture
  vtkWebGPUComputeTextureView
  vtkWebGPUConfiguration
  vtkWebGPUDeepFramebuffer
  vtkWebGPUGlyph3DMapper
  vtkWebGPUHardwareSelector
  vtkWebGPUHelpers
  vtkWebGPUHexagonalBokehBlurPass
  vtkWebGPUImageMapper
  vtkWebGPUImageSliceMapper
  vtkWebGPULight
  vtkWebGPUPolyDataMapper
  vtkWebGPUPolyDataMapper2D
  vtkWebGPUProperty
  vtkWebGPUProcTable
  vtkWebGPURenderPipelineCache
  vtkWebGPURenderTextureCache
  vtkWebGPURenderTextureDeviceResource
  vtkWebGPURenderWindow
  vtkWebGPURenderer
  vtkWebGPUSSAAPass
  vtkWebGPUSSAOPass
  vtkWebGPUShaderDatabase
  vtkWebGPUShaderProperty
  vtkWebGPUSharedTexture
  vtkWebGPUSkybox
  vtkWebGPUTexture
  vtkWebGPUTextureDeviceResource
  vtkWebGPUTextureView
  vtkWebGPUShadowMapBakerPass
  vtkWebGPUShadowMapPass
  vtkWebGPUToneMappingPass
  vtkWebGPUUniforms
  vtkWebGPUContextDevice2D
  vtkWebGPUContextActor)

set(private_headers
  "Private/vtkWebGPUBoundaryEdges.h"
  "Private/vtkWebGPUEdgeFlags.h"
  "Private/vtkWebGPUActorInternals.h"
  "Private/vtkWebGPUProcDispatch.h"
  "Private/vtkWebGPUBindGroupInternals.h"
  "Private/vtkWebGPUBindGroupLayoutInternals.h"
  "Private/vtkWebGPUBufferInternals.h"
  "Private/vtkWebGPUComputeBufferInternals.h"
  "Private/vtkWebGPUComputePassInternals.h"
  "Private/vtkWebGPUComputePassTextureStorageInternals.h"
  "Private/vtkWebGPUComputePassBufferStorageInternals.h"
  "Private/vtkWebGPUConfigurationInternals.h"
  "Private/vtkWebGPUEnvironmentMap.h"
  "Private/vtkWebGPUFXAAFilter.h"
  "Private/vtkWebGPUHandle.h"
  "Private/vtkWebGPUImageProcessingStage.h"
  "Private/vtkWebGPUMipmapGenerator.h"
  "Private/vtkWebGPUPipelineLayoutInternals.h"
  "Private/vtkWebGPUPointCloudMapperInternals.h"
  "Private/vtkWebGPUShadowMaps.h"
  "Private/vtkWebGPUAMRMapperInternals.h"
  "Private/vtkAMRToBricksHelper.h"
  "Private/vtkHyperTreeGridToBricksHelper.h"
  "Private/vtkOverlappingAMRToBricksHelper.h"
  "Private/vtkWebGPUPolyDataMapper2DInternals.h"
  "Private/vtkWebGPUProcLoader.h"
  "Private/vtkWebGPURenderPassCreateInfoInternals.h"
  "Private/vtkWebGPURenderPassDescriptorInternals.h"
  "Private/vtkWebGPURenderPipelineDescriptorInternals.h"
  "Private/vtkWebGPUShaderModuleInternals.h"
  "Private/vtkWebGPUSlangInternals.h"
  "Private/vtkWebGPUSlangDeviceBuffers.h"
  "Private/vtkWebGPUSlangParameterBlocks.h"
  "Private/vtkWebGPUTextureInternals.h"
  "Private/vtkWebGPUBatchedLabeledDataMapperInternals.h"
  "Private/vtkWebGPUContextDevice2DPrivate.h")

set(private_sources
  "Private/vtkWebGPUBoundaryEdges.cxx"
  "Private/vtkWebGPUProcDispatch.cxx"
  "Private/vtkWebGPUBindGroupInternals.cxx"
  "Private/vtkWebGPUBindGroupLayoutInternals.cxx"
  "Private/vtkWebGPUBufferInternals.cxx"
  "Private/vtkWebGPUComputeBufferInternals.cxx"
  "Private/vtkWebGPUComputePassInternals.cxx"
  "Private/vtkWebGPUComputePassTextureStorageInternals.cxx"
  "Private/vtkWebGPUComputePassBufferStorageInternals.cxx"
  "Private/vtkWebGPUConfigurationInternals.cxx"
  "Private/vtkWebGPUMipmapGenerator.cxx"
  "Private/vtkWebGPUEnvironmentMap.cxx"
  "Private/vtkWebGPUFXAAFilter.cxx"
  "Private/vtkWebGPUImageProcessingStage.cxx"
  "Private/vtkWebGPUPipelineLayoutInternals.cxx"
  "Private/vtkWebGPUPointCloudMapperInternals.cxx"
  "Private/vtkWebGPUShadowMaps.cxx"
  "Private/vtkWebGPUAMRMapperInternals.cxx"
  "Private/vtkAMRToBricksHelper.cxx"
  "Private/vtkHyperTreeGridToBricksHelper.cxx"
  "Private/vtkOverlappingAMRToBricksHelper.cxx"
  "Private/vtkWebGPUPolyDataMapper2DInternals.cxx"
  "Private/vtkWebGPUProcLoader.cxx"
  "Private/vtkWebGPURenderPassCreateInfoInternals.cxx"
  "Private/vtkWebGPURenderPassDescriptorInternals.cxx"
  "Private/vtkWebGPURenderPipelineDescriptorInternals.cxx"
  "Private/vtkWebGPUShaderModuleInternals.cxx"
  "Private/vtkWebGPUSlangInternals.cxx"
  "Private/vtkWebGPUSlangDeviceBuffers.cxx"
  "Private/vtkWebGPUSlangParameterBlocks.cxx"
  "Private/vtkWebGPUTextureInternals.cxx"
  "Private/vtkWebGPUBatchedLabeledDataMapperInternals.cxx")

# setup factory overrides NI - Not Implemented
set(webgpu_overrides
  Actor
  BatchedLabeledDataMapper
  # NI: BillboardTextActor3D
  Camera
  CameraPass
  ClearRGBPass
  CompositePolyDataMapperDelegator
  ContextActor
  ContextDevice2D
  # NI: LabeledContourMapper
  HardwareSelector
  HexagonalBokehBlurPass
  ImageMapper
  ImageSliceMapper
  Glyph3DMapper
  # NI: HyperTreeGridMapper
  Light
  # NI: PointGaussianMapper
  PolyDataMapper
  PolyDataMapper2D
  Property
  ShaderProperty
  Uniforms
  Renderer
  # NI: RenderTimerLog
  SSAAPass
  SSAOPass
  Skybox
  # NI: TextActor
  # NI: TextActor3D
  # NI: TextMapper
  Texture
  ShadowMapBakerPass
  ShadowMapPass
  ToneMappingPass)

unset(wgsl_shader_sources)
unset(private_wgsl_shader_headers)
unset(public_wgsl_shader_headers)
set(private_shader_files
  wgsl/BoundaryEdgesProject.wgsl
  wgsl/BoundaryEdgesDistance.wgsl
  wgsl/ABufferResolve.wgsl
  wgsl/ActorColorOptions.wgsl
  wgsl/ActorRenderOptions.wgsl
  wgsl/ActorTransform.wgsl
  wgsl/ContextDevice2D.wgsl
  wgsl/CopyDepthTextureToBuffer.wgsl
  wgsl/FrustumCullingShader.wgsl
  wgsl/FXAA.wgsl
  wgsl/IBLBRDFLookupTable.wgsl
  wgsl/IBLCommon.wgsl
  wgsl/IBLEnvironmentCube.wgsl
  wgsl/IBLIrradiance.wgsl
  wgsl/IBLPrefilter.wgsl
  wgsl/IBLSphericalHarmonics.wgsl
  wgsl/OcclusionCullingCopyDepthTexture.wgsl
  wgsl/OcclusionCullingDepthMipmaps.wgsl
  wgsl/OcclusionCullingPropsCulling.wgsl
  wgsl/PBRFunctions.wgsl
  wgsl/PointCloudMapperCopyDepthFromWindow.wgsl
  wgsl/PointCloudMapperCopyDepthToWindow.wgsl
  wgsl/PointCloudMapperShader.wgsl
  wgsl/ComputeAMRVolume.wgsl
  wgsl/SceneLight.wgsl
  wgsl/SceneShadows.wgsl
  wgsl/SceneTransform.wgsl
  wgsl/StereoCompositor.wgsl
  wgsl/Utilities.wgsl
  wgsl/VTKCellToGraphicsPrimitive.wgsl
  wgsl/vtkPolyData2DVSWGSL.wgsl
  wgsl/vtkPolyData2DFSWGSL.wgsl
  wgsl/vtkPolyDataVSWGSL.wgsl
  wgsl/vtkPolyDataFSWGSL.wgsl
  wgsl/vtkSSAAPassFSWGSL.wgsl
  wgsl/vtkSSAOPassWGSL.wgsl
  slang/vtkPolyDataSurfaceSlang.slang
  slang/vtkLabelsSlang.slang
  slang/vtkPolyData2DSlang.slang
  slang/vtkPointCloudSlang.slang
  slang/vtkBackgroundSlang.slang
  slang/vtkColorCopySlang.slang
  slang/vtkCopyDepthTextureToBufferSlang.slang
  slang/vtkSkyboxSlang.slang
  slang/vtkABufferResolveSlang.slang
  slang/vtkPointCloudCopyDepthFromWindowSlang.slang
  slang/vtkPointCloudCopyDepthToWindowSlang.slang
  slang/vtkCellToGraphicsPrimitiveSlang.slang
  slang/vtkFrustumCullingSlang.slang
  slang/vtkOcclusionCullingCopyDepthTextureSlang.slang
  slang/vtkOcclusionCullingDepthMipmapsSlang.slang
  slang/vtkOcclusionCullingPropsCullingSlang.slang
  slang/vtkContextDevice2DSlang.slang
  slang/vtkComputeThreadsSlang.slang
  slang/vtkSSAOSlang.slang)

set(public_shader_files
  Testing/Cxx/TestShaders/TestComputePassShader.wgsl
  Testing/Cxx/TestShaders/TestComputePassChainedShader.wgsl
  Testing/Cxx/TestShaders/TestComputePassUniformShader.wgsl
  Testing/Cxx/TestShaders/TestComputeTextureShader.wgsl
  Testing/Cxx/TestShaders/TestComputeModifyPointColorsShader.wgsl
  Testing/Cxx/TestShaders/TestComputeModifyPointPositionsShader.wgsl
  Testing/Cxx/TestShaders/TestComputeModifyCellColorsShader.wgsl)

foreach(file IN LISTS private_shader_files)
  vtk_encode_string(
    INPUT "${file}"
    EXPORT_SYMBOL "VTKRENDERINGWEBGPU_EXPORT"
    EXPORT_HEADER "vtkRenderingWebGPUModule.h"
    HEADER_OUTPUT header
    SOURCE_OUTPUT source)
  list(APPEND wgsl_shader_sources "${source}")
  list(APPEND private_wgsl_shader_headers "${header}")
endforeach()

foreach(file IN LISTS public_shader_files)
  vtk_encode_string(
    INPUT "${file}"
    EXPORT_SYMBOL "VTKRENDERINGWEBGPU_EXPORT"
    EXPORT_HEADER "vtkRenderingWebGPUModule.h"
    HEADER_OUTPUT header
    SOURCE_OUTPUT source
    ABI_MANGLE_HEADER "vtkABINamespace.h"
    ABI_MANGLE_SYMBOL_BEGIN "VTK_ABI_NAMESPACE_BEGIN"
    ABI_MANGLE_SYMBOL_END "VTK_ABI_NAMESPACE_END")
  list(APPEND wgsl_shader_sources "${source}")
  list(APPEND public_wgsl_shader_headers "${header}")
endforeach()

foreach(webgpu_override IN LISTS webgpu_overrides)
  vtk_object_factory_declare(
    BASE "vtk${webgpu_override}"
    OVERRIDE "vtkWebGPU${webgpu_override}")
endforeach()

set(generated_headers vtk_wgpu.h)

set(headers)

foreach(generated_header IN LISTS generated_headers)
  configure_file("${CMAKE_CURRENT_SOURCE_DIR}/${generated_header}.in"
                 "${CMAKE_CURRENT_BINARY_DIR}/${generated_header}" @ONLY)
  list(APPEND headers "${CMAKE_CURRENT_BINARY_DIR}/${generated_header}")
endforeach()

if((CMAKE_SYSTEM_NAME STREQUAL "Emscripten")
   AND (VTK_USE_X
        OR VTK_USE_Wayland
        OR VTK_USE_COCOA
        OR VTK_USE_WIN32
       ))
  message(FATAL_ERROR "VTK_USE_{X,Wayland,COCOA,WIN32} is not supported with emscripten.")
endif()
set(has_vtkRenderWindow_override 0)
set(vtk_webgpu_factory_override_classname "")
if(NOT VTK_DEFAULT_RENDER_WINDOW_HEADLESS)
  set(vtk_webgpu_factory_override_classname "vtkWebGPURenderWindow")
  set(has_vtkRenderWindow_override 1)
endif()

if(NOT has_vtkRenderWindow_override)
  message(
    FATAL_ERROR
      "A render window factory override was not found!"
      "This module currently supports rendering on X11, Wayland, macOS, Windows and"
      "Emscripten platforms."
      "However, you can still execute webgpu compute pipelines.")
endif()

list(APPEND classes ${vtk_webgpu_factory_override_classname})

if(has_vtkRenderWindow_override)
  vtk_object_factory_declare(
    BASE vtkRenderWindow
    OVERRIDE ${vtk_webgpu_factory_override_classname})
endif()
vtk_object_factory_configure(
  SOURCE_FILE vtk_object_factory_source
  HEADER_FILE vtk_object_factory_header
  EXPORT_MACRO "VTKRENDERINGWEBGPU_EXPORT")

vtk_module_add_module(VTK::RenderingWebGPU
  CLASSES ${classes}
  SOURCES ${vtk_object_factory_source} ${wgsl_shader_sources} ${private_sources}
  HEADERS ${headers}
  NOWRAP_HEADERS ${public_wgsl_shader_headers}
  PRIVATE_HEADERS  ${vtk_object_factory_header} ${vtk_wgpu_private_headers} ${private_wgsl_shader_headers} ${private_headers})

# VTK always compiles, and always exposes to consumers, its own vendored copy of
# the WebGPU headers rather than whichever copy the implementation happens to
# ship. VTK::webgpuheaders is listed as a public dependency in vtk.module, so its
# include directory is searched before the implementation's, and it is a real
# exported module so downstream find_package(VTK) resolves it.
#
# The vendored copy is the upstream webgpu-headers C API, not an implementation's
# generated header, so no implementation can change the API VTK compiles against
# underneath it. Implementation-specific extensions VTK uses are declared in
# Rendering/WebGPU/Private/vtkWebGPUImplExtensions.h.
#
# The wgpu* names are redirected to Private/vtkWebGPUProcDispatch.h with a
# forced include rather than edits to every source: it covers the module and its
# tests, and never reaches an installed header or a consumer's build.
if(NOT CMAKE_SYSTEM_NAME STREQUAL "Emscripten")
  set(_vtk_webgpu_dispatch_header
    "${CMAKE_CURRENT_SOURCE_DIR}/Private/vtkWebGPUProcDispatch.h")
  if(MSVC)
    set(_vtk_webgpu_force_include "/FI${_vtk_webgpu_dispatch_header}")
  else()
    set(_vtk_webgpu_force_include "-include${_vtk_webgpu_dispatch_header}")
  endif()
  vtk_module_compile_options(VTK::RenderingWebGPU
    PRIVATE "${_vtk_webgpu_force_include}")
endif()

# The module compiles against the WebGPU C API only, so it no longer needs the
# C++20 that the generated C++ wrapper required.

if(CMAKE_SYSTEM_NAME STREQUAL "Emscripten")
  vtk_module_compile_options(VTK::RenderingWebGPU
    PUBLIC "--use-port=emdawnwebgpu")
  vtk_module_link_options(VTK::RenderingWebGPU
    PUBLIC "--use-port=emdawnwebgpu")
else()
  if(VTK_USE_X)
    vtk_module_find_package(PACKAGE X11)
    vtk_module_link(VTK::RenderingWebGPU
      PUBLIC X11::X11)
    if(TARGET X11::Xcursor)
      vtk_module_link(VTK::RenderingWebGPU
        PRIVATE X11::Xcursor)
    else()
      message(WARNING "X11::Xcursor not found; custom cursors will be ignored.")
    endif()
    set_property(SOURCE vtkWebGPURenderWindow.cxx
      APPEND PROPERTY COMPILE_DEFINITIONS "VTK_USE_X=1")
  elseif(VTK_USE_Wayland)
    vtk_module_find_package(PACKAGE WAYLAND)
    vtk_module_link(VTK::RenderingWebGPU
      PUBLIC WAYLAND::Client)
    set_property(SOURCE vtkWebGPURenderWindow.cxx
      APPEND PROPERTY COMPILE_DEFINITIONS "VTK_USE_Wayland=1")
  elseif(VTK_USE_COCOA)
    # TODO
  elseif(VTK_USE_WIN32_OPENGL) # FIXME: We need a VTK_USE_WIN32_WINDOW flag here
    # TODO
  endif()
  find_package(Threads REQUIRED)
endif()

# Only non-relocatable builds may embed the configured library as a fallback,
# after VTK_WEBGPU_LIBRARY and the usual library search.
if(VTK_USE_DAWN_WEBGPU AND NOT VTK_RELOCATABLE_INSTALL)
  set_property(SOURCE "Private/vtkWebGPUProcLoader.cxx" APPEND PROPERTY COMPILE_DEFINITIONS
    "VTK_WEBGPU_CONFIGURED_LIBRARY=\"$<TARGET_FILE:dawn::webgpu_dawn>\"")
endif()

# `vtkdawn-binaries` contains Dawn's WebGPU library. Only versions whose
# `webgpu.h` matches `ThirdParty/webgpuheaders` work, so recheck the header
# before changing this pin. `CMake/setup.py.in` limits it to macOS 12 and newer.
set_property(GLOBAL APPEND
  PROPERTY
    vtk_required_python_modules "vtkdawn-binaries==20260923.214225")
