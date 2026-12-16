# These exercise what only the WebGPU mapper offers, so there is one backend to ask for.
vtk_add_test_cxx(vtkRenderingVolumeWebGPUCxxTests tests
  --vtk-factory-prefer RenderingBackend=WebGPU
  TestWebGPUExternalVolumeMapper.cxx,NO_DATA,NO_VALID
  TestWebGPUVolumeAdaptiveSampling.cxx,NO_DATA,NO_VALID
  TestWebGPUVolumeBlendModes.cxx,NO_DATA,NO_VALID
  TestWebGPUVolumeCameraInside.cxx,NO_DATA,NO_VALID
  TestWebGPUVolumeInterpolationAndLevel.cxx,NO_DATA,NO_VALID
  TestWebGPUVolumeMasks.cxx,NO_DATA,NO_VALID
  TestWebGPUVolumeMixedGeometry.cxx,NO_DATA,NO_VALID
  TestWebGPUVolumeOverlap.cxx,NO_DATA,NO_VALID
  TestWebGPUVolumeRayCast.cxx,NO_DATA,NO_VALID
  TestWebGPUVolumeScattering.cxx,NO_DATA,NO_VALID
  TestWebGPUVolumeSeparateProps.cxx,NO_DATA,NO_VALID
  TestWebGPUVolumeStereoEyes.cxx,NO_DATA,NO_VALID
  TestWebGPUVolumeStreaming.cxx,NO_DATA,NO_VALID
  TestSlangVolumeHooks.cxx,NO_DATA,NO_VALID
  TestSlangVolumeParity.cxx,NO_DATA,NO_VALID
  TestSlangVolumeScattering.cxx,NO_DATA,NO_VALID)

vtk_test_cxx_executable(vtkRenderingVolumeWebGPUCxxTests tests
  RENDERING_FACTORY
  )

set_property(TEST
  VTK::RenderingVolumeWebGPUCxx-TestWebGPUVolumeScattering
  VTK::RenderingVolumeWebGPUCxx-TestWebGPUVolumeStereoEyes
  VTK::RenderingVolumeWebGPUCxx-TestSlangVolumeHooks
  VTK::RenderingVolumeWebGPUCxx-TestSlangVolumeScattering
  APPEND PROPERTY FAIL_REGULAR_EXPRESSION "Validation error")
