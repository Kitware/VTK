vtk_module_find_package(
  PACKAGE anari
  VERSION 0.12.1
  FORWARD_VERSION_REQ MINOR
  CONFIG_MODE)

option(VTK_ANARI_ENABLE_NVTX "Enable NVTX instrumentation" OFF)
mark_as_advanced(VTK_ANARI_ENABLE_NVTX)

if(VTK_ANARI_ENABLE_NVTX)
  # If not found, set CUDAToolkit_ROOT env variable.
  # e.g. export CUDAToolkit_ROOT=<path>
  vtk_module_find_package(
    PACKAGE CUDAToolkit
    COMPONENTS CUDA::nvToolsExt)
endif()

set(classes
  vtkANARIMaterialLibrary
  vtkAnariActorNode
  vtkAnariCameraNode
  vtkAnariCompositePolyDataMapperNode
  vtkAnariDevice
  vtkAnariGlyph3DMapperNode
  vtkAnariGPUInfoList
  vtkAnariLightNode
  vtkAnariPolyDataMapper2D
  vtkAnariPolyDataMapperNode
  vtkAnariRenderer
  vtkAnariRenderWindow
  vtkAnariSceneGraph
  vtkAnariTexture
  vtkAnariViewNodeFactory
  vtkAnariFollowerNode
  vtkAnariProfiling
  vtkAnariVolumeNode
  vtkAnariVolumeMapper
  vtkAnariVolumeMapperNode
)

set(nowrap_classes
  vtkAnariPolyDataMapperInheritInterface
  vtkAnariProfiling
)

set(private_classes
  Private/vtkAnariOverlayAdapter
  Private/vtkAnariOverlayCanvas
  Private/vtkAnariOverlays
)

set(class_overrides
  RenderWindow
  VolumeMapper
  PolyDataMapper2D
  Texture)

foreach(class_name IN LISTS class_overrides)
  vtk_object_factory_declare(
    BASE "vtk${class_name}"
    OVERRIDE "vtkAnari${class_name}"
  )
endforeach()

vtk_object_factory_configure(
  SOURCE_FILE vtk_object_factory_source
  HEADER_FILE vtk_object_factory_header
  EXPORT_MACRO "VTKRENDERINGANARICORE_EXPORT"
)

vtk_module_add_module(VTK::RenderingAnariCore
  HEADER_DIRECTORIES
  CLASSES ${classes}
  SOURCES ${vtk_object_factory_source}
  NOWRAP_CLASSES ${nowrap_classes}
  PRIVATE_CLASSES ${private_classes}
  PRIVATE_HEADERS ${vtk_object_factory_header})

vtk_module_link(VTK::RenderingAnariCore
  PUBLIC
  anari::anari
  VTK::FiltersGeometry
  VTK::FiltersSources
  PRIVATE
  VTK::RenderingCore
  $<$<BOOL:${VTK_ANARI_ENABLE_NVTX}>:CUDA::nvToolsExt>
)

vtk_module_definitions(VTK::RenderingAnariCore
  PRIVATE
  $<$<BOOL:${VTK_ANARI_ENABLE_NVTX}>:USE_NVTX>
)

vtk_add_test_mangling(VTK::RenderingAnariCore)
