set(classes
  QVTKWebGPUWidget)

include(vtkQt)
set(qt_components
  Widgets)

vtk_module_find_package(
  PACKAGE "Qt${vtk_qt_major_version}"
  VERSION 5.9
  COMPONENTS ${qt_components}
  FORWARD_VERSION_REQ MINOR
  VERSION_VAR "Qt${vtk_qt_major_version}_VERSION")

# QVTKWebGPUWidget is a QRhiWidget, which appeared in Qt 6.7. With an older Qt,
# or with this option off, it is a QWidget that paints each image read back
# from the GPU.
set(_vtk_qtwebgpu_qt_has_qrhiwidget OFF)
if (Qt${vtk_qt_major_version}_VERSION VERSION_GREATER_EQUAL "6.7")
  set(_vtk_qtwebgpu_qt_has_qrhiwidget ON)
endif ()
cmake_dependent_option(VTK_QTWEBGPU_USE_QRHIWIDGET
  "Make QVTKWebGPUWidget a QRhiWidget, which shares images with Qt on the GPU where it can. Needs Qt's private Gui module."
  ON
  "_vtk_qtwebgpu_qt_has_qrhiwidget" OFF)
mark_as_advanced(VTK_QTWEBGPU_USE_QRHIWIDGET)
# For the tests, which are configured from another directory.
set_property(GLOBAL PROPERTY _vtk_qtwebgpu_use_qrhiwidget "${VTK_QTWEBGPU_USE_QRHIWIDGET}")

set(sources)
set(private_headers)
if (VTK_QTWEBGPU_USE_QRHIWIDGET)
  # The QRhi API (rhi/qrhi.h) that hands textures to the QRhiWidget is only
  # semi-public: it comes with Qt's private Gui module, with compatibility kept
  # within a minor release only. Qt 6.9 split private modules into packages of
  # their own. Qt warns about every use of a private module; this one is known.
  set(QT_NO_PRIVATE_MODULE_WARNING ON)
  if (NOT TARGET "Qt${vtk_qt_major_version}::GuiPrivate")
    vtk_module_find_package(PRIVATE_IF_SHARED
      PACKAGE "Qt${vtk_qt_major_version}"
      OPTIONAL_COMPONENTS GuiPrivate)
  endif ()
  set(_vtk_qtwebgpu_has_gui_private OFF)
  if (TARGET "Qt${vtk_qt_major_version}::GuiPrivate")
    set(_vtk_qtwebgpu_has_gui_private ON)
    # Before Qt 6.9 the Gui package defines the target even when the private
    # headers are packaged separately and not installed. Its include
    # directories are then missing, which CMake only reports later, as a
    # generic error. Qt makes each directory conditional on the module having
    # private headers; other generator expressions are left to CMake.
    get_target_property(_vtk_qtwebgpu_gui_private_includes
      "Qt${vtk_qt_major_version}::GuiPrivate" INTERFACE_INCLUDE_DIRECTORIES)
    if (_vtk_qtwebgpu_gui_private_includes)
      foreach (_vtk_qtwebgpu_include IN LISTS _vtk_qtwebgpu_gui_private_includes)
        string(REGEX REPLACE "^\\$<\\$<BOOL:\\$<TARGET_PROPERTY:[^>]*>>:(.*)>$" "\\1"
          _vtk_qtwebgpu_include "${_vtk_qtwebgpu_include}")
        if (_vtk_qtwebgpu_include AND
            NOT _vtk_qtwebgpu_include MATCHES "\\$<" AND
            NOT IS_DIRECTORY "${_vtk_qtwebgpu_include}")
          set(_vtk_qtwebgpu_has_gui_private OFF)
        endif ()
      endforeach ()
    endif ()
  endif ()
  if (NOT _vtk_qtwebgpu_has_gui_private)
    message(FATAL_ERROR
      "VTK_QTWEBGPU_USE_QRHIWIDGET needs Qt's private Gui module and its headers, "
      "which were not found. Install them (some distributions package them "
      "separately, for instance as qt6-base-private-dev), or turn "
      "VTK_QTWEBGPU_USE_QRHIWIDGET off to build QVTKWebGPUWidget as a QWidget "
      "that reads every image back to the CPU.")
  endif ()

  # Each image is shared with Qt's default graphics API on the GPU where the
  # platform allows it; see QVTKWebGPUSharedFrame.
  list(APPEND sources
    QVTKWebGPUSharedFrame.cxx)
  list(APPEND private_headers
    QVTKWebGPUSharedFrame.h)
  set(_vtk_qtwebgpu_share_with_opengl OFF)
  if (APPLE)
    # Metal: an IOSurface.
    list(APPEND sources
      QVTKWebGPUMetalTexture.mm)
    list(APPEND private_headers
      QVTKWebGPUMetalTexture.h)
    if (VTK_REQUIRED_OBJCXX_FLAGS)
      set_source_files_properties(QVTKWebGPUMetalTexture.mm
        PROPERTIES COMPILE_FLAGS "${VTK_REQUIRED_OBJCXX_FLAGS}")
    endif ()
  elseif (WIN32)
    # Direct3D 11: a texture shared through an NT handle.
    list(APPEND sources
      QVTKWebGPUSharedFrameD3D11.cxx)
  elseif (UNIX AND NOT ANDROID AND NOT EMSCRIPTEN)
    # OpenGL: memory that Vulkan, loaded at run time, allocates and exports.
    list(APPEND sources
      QVTKWebGPUSharedFrameOpenGL.cxx)
    list(APPEND private_headers
      QVTKWebGPUVulkan.h
      QVTKWebGPUVulkanAllocator.h)
    set(_vtk_qtwebgpu_share_with_opengl ON)
  endif ()
endif ()

# Configure the module specific settings into a module configured header.
configure_file(
  "${CMAKE_CURRENT_SOURCE_DIR}/vtkGUISupportQtWebGPUConfigure.h.in"
  "${CMAKE_CURRENT_BINARY_DIR}/vtkGUISupportQtWebGPUConfigure.h")

set(CMAKE_AUTOMOC 1)

vtk_module_add_module(VTK::GUISupportQtWebGPU
  CLASSES ${classes}
  SOURCES ${sources}
  HEADERS "${CMAKE_CURRENT_BINARY_DIR}/vtkGUISupportQtWebGPUConfigure.h"
  PRIVATE_HEADERS ${private_headers})

foreach(_qt_comp IN LISTS qt_components)
  list(APPEND qt_modules "Qt${vtk_qt_major_version}::${_qt_comp}")
endforeach()

vtk_module_definitions(VTK::GUISupportQtWebGPU PRIVATE QT_NO_KEYWORDS)
if (VTK_QTWEBGPU_USE_QRHIWIDGET AND _vtk_qtwebgpu_share_with_opengl)
  vtk_module_definitions(VTK::GUISupportQtWebGPU PRIVATE VTK_QTWEBGPU_SHARE_WITH_OPENGL)
endif ()
vtk_module_link(VTK::GUISupportQtWebGPU PUBLIC ${qt_modules})
if (VTK_QTWEBGPU_USE_QRHIWIDGET)
  vtk_module_link(VTK::GUISupportQtWebGPU PRIVATE "Qt${vtk_qt_major_version}::GuiPrivate")
  if (APPLE)
    vtk_module_link(VTK::GUISupportQtWebGPU
      PRIVATE
        "-framework CoreFoundation"
        "-framework IOSurface"
        "-framework Metal")
  elseif (_vtk_qtwebgpu_share_with_opengl)
    vtk_module_link(VTK::GUISupportQtWebGPU PRIVATE ${CMAKE_DL_LIBS})
  endif ()
endif ()

vtk_add_test_mangling(VTK::GUISupportQtWebGPU)
