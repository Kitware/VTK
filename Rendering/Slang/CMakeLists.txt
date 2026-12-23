# SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
# SPDX-License-Identifier: BSD-3-Clause
if (VTK_USE_SLANG)
  vtk_module_find_package(PRIVATE_IF_SHARED
    PACKAGE SlangKit
    VERSION 0.1)

  # SlangKit 0.1 packages exist both with and without the intersection module.
  if (NOT CMAKE_CROSSCOMPILING OR CMAKE_CROSSCOMPILING_EMULATOR)
    include(CMakePushCheckState)
    include(CheckCXXSourceRuns)
    cmake_push_check_state(RESET)
    set(CMAKE_REQUIRED_LIBRARIES SlangKit::SlangKit)
    # try_run builds in Debug unless CMAKE_TRY_COMPILE_CONFIGURATION says
    # otherwise, and with MSVC a Debug program crashes calling a Release
    # SlangKit: build the check in the configuration of the build.
    set(slangkit_set_try_compile_configuration OFF)
    if (CMAKE_BUILD_TYPE AND NOT CMAKE_TRY_COMPILE_CONFIGURATION)
      set(CMAKE_TRY_COMPILE_CONFIGURATION "${CMAKE_BUILD_TYPE}")
      set(slangkit_set_try_compile_configuration ON)
    endif ()
    if (CMAKE_HOST_WIN32 AND WIN32)
      get_target_property(slangkit_library SlangKit::SlangKit LOCATION)
      get_filename_component(slangkit_bindir "${slangkit_library}" DIRECTORY)
      set(slangkit_saved_path "$ENV{PATH}")
      set(ENV{PATH} "${slangkit_bindir};$ENV{PATH}")
    endif ()
    # Recheck when a package is replaced in place with the same version.
    unset(vtk_slangkit_has_intersect CACHE)
    check_cxx_source_runs([=[
      #include <SlangKitCompiler.h>
      int main()
      {
        return slangkit::Compiler::librarySource("slangkit_intersect").empty();
      }
    ]=] vtk_slangkit_has_intersect)
    if (CMAKE_HOST_WIN32 AND WIN32)
      set(ENV{PATH} "${slangkit_saved_path}")
    endif ()
    if (slangkit_set_try_compile_configuration)
      unset(CMAKE_TRY_COMPILE_CONFIGURATION)
    endif ()
    cmake_pop_check_state()
    if (NOT vtk_slangkit_has_intersect)
      message(FATAL_ERROR
        "VTK_USE_SLANG requires a working SlangKit with the bundled "
        "slangkit_intersect module. Set SlangKit_DIR to a build or installation "
        "that provides it.")
    endif ()
  else ()
    message(STATUS
      "Cannot run the SlangKit check without a cross-compiling emulator. "
      "The target SlangKit must provide slangkit_intersect.")
  endif ()
endif ()

set(classes
  vtkSlangShaderManager)

vtk_module_add_module(VTK::RenderingSlang
  CLASSES ${classes})

if (VTK_USE_SLANG)
  vtk_module_link(VTK::RenderingSlang
    PRIVATE
      SlangKit::SlangKit)
  vtk_module_definitions(VTK::RenderingSlang
    PRIVATE
      VTK_RENDERINGSLANG_USE_SLANGKIT)
endif ()
