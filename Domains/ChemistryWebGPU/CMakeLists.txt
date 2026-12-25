set(classes
  vtkWebGPUMoleculeMapper)

set(private_headers
  "Private/vtkWebGPUMoleculeMapperInternals.h")

set(private_sources
  "Private/vtkWebGPUMoleculeMapperInternals.cxx")

set(shader_files
  slang/vtkMoleculeSlang.slang)

set(sources)
foreach (shader_file IN LISTS shader_files)
  vtk_encode_string(
    INPUT         "${shader_file}"
    EXPORT_HEADER "vtkDomainsChemistryWebGPUModule.h"
    EXPORT_SYMBOL "VTKDOMAINSCHEMISTRYWEBGPU_NO_EXPORT"
    HEADER_OUTPUT header
    SOURCE_OUTPUT source)
  list(APPEND sources ${source})
  list(APPEND private_headers ${header})
endforeach ()

vtk_object_factory_declare(
  BASE "vtkMoleculeMapper"
  OVERRIDE "vtkWebGPUMoleculeMapper")

vtk_object_factory_configure(
  SOURCE_FILE vtk_object_factory_source
  HEADER_FILE vtk_object_factory_header
  EXPORT_MACRO "VTKDOMAINSCHEMISTRYWEBGPU_EXPORT")

vtk_module_add_module(VTK::DomainsChemistryWebGPU
  CLASSES ${classes}
  SOURCES ${sources} ${private_sources} ${vtk_object_factory_source}
  PRIVATE_HEADERS ${private_headers} ${vtk_object_factory_header})

vtk_module_compile_features(VTK::DomainsChemistryWebGPU PUBLIC cxx_std_17)

# This module calls the wgpu* entry points directly, and VTK links no
# implementation, so those names are not bound at link time. VTK::RenderingWebGPU
# redirects them to the table it resolves at runtime with a forced include; do
# the same here so the calls reach that table rather than an undefined symbol.
if(NOT CMAKE_SYSTEM_NAME STREQUAL "Emscripten")
  set(_vtk_webgpu_dispatch_header
    "${CMAKE_CURRENT_SOURCE_DIR}/../../Rendering/WebGPU/Private/vtkWebGPUProcDispatch.h")
  if(MSVC)
    set(_vtk_webgpu_force_include "/FI${_vtk_webgpu_dispatch_header}")
  else()
    set(_vtk_webgpu_force_include "-include${_vtk_webgpu_dispatch_header}")
  endif()
  vtk_module_compile_options(VTK::DomainsChemistryWebGPU
    PRIVATE "${_vtk_webgpu_force_include}")
endif()
vtk_add_test_mangling(VTK::DomainsChemistryWebGPU)
