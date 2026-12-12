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

set(sources)
set(private_headers)
set(VTK_QTWEBGPU_SHARE_WITH_OPENGL OFF)
if (VTK_QTWEBGPU_USE_QRHIWIDGET)
  # The QRhi API (rhi/qrhi.h) that hands textures to the QRhiWidget is only
  # semi-public: it comes with Qt's private Gui module, with compatibility kept
  # within a minor release only. Qt warns about every use of a private module;
  # this one is known. The option requires Qt 6.7, so this is Qt 6.
  set(QT_NO_PRIVATE_MODULE_WARNING ON)
  set(_vtk_qtwebgpu_has_gui_private OFF)
  if (Qt6_VERSION VERSION_GREATER_EQUAL "6.9")
    # Qt 6.9 split private modules into packages of their own.
    vtk_module_find_package(PRIVATE_IF_SHARED
      PACKAGE Qt6
      OPTIONAL_COMPONENTS GuiPrivate)
    if (Qt6GuiPrivate_FOUND)
      set(_vtk_qtwebgpu_has_gui_private ON)
    endif ()
  elseif (TARGET Qt6::GuiPrivate)
    # Before Qt 6.9 the Gui package defines the target, even when the private
    # headers are packaged separately and not installed. CMake then reports
    # missing include directories later, as a generic error. Qt installs the
    # private headers in a versioned directory of the public ones; say so when
    # they are not there.
    set(_vtk_qtwebgpu_has_gui_private ON)
    set(_vtk_qtwebgpu_has_qrhi_header OFF)
    get_target_property(_vtk_qtwebgpu_gui_includes
      Qt6::Gui INTERFACE_INCLUDE_DIRECTORIES)
    foreach (_vtk_qtwebgpu_include IN LISTS _vtk_qtwebgpu_gui_includes)
      if (EXISTS "${_vtk_qtwebgpu_include}/${Qt6_VERSION}/QtGui/rhi/qrhi.h")
        set(_vtk_qtwebgpu_has_qrhi_header ON)
      endif ()
    endforeach ()
    if (NOT _vtk_qtwebgpu_has_qrhi_header)
      message(WARNING
        "Qt's private Gui headers (rhi/qrhi.h) were not found next to the "
        "public ones. If the build fails for lack of them, install them (some "
        "distributions package them separately, for instance as "
        "qt6-base-private-dev), or turn VTK_QTWEBGPU_USE_QRHIWIDGET off.")
    endif ()
  endif ()
  if (NOT _vtk_qtwebgpu_has_gui_private)
    message(FATAL_ERROR
      "VTK_QTWEBGPU_USE_QRHIWIDGET needs Qt's private Gui module, which was "
      "not found. Install it (some distributions package it separately, for "
      "instance as qt6-base-private-dev), or turn VTK_QTWEBGPU_USE_QRHIWIDGET "
      "off to build QVTKWebGPUWidget as a QWidget that reads every image back "
      "to the CPU.")
  endif ()

  # Each image is shared on the GPU with the graphics API that Qt draws with by
  # default on the platform, where there is a way to; see QVTKWebGPUSharedFrame.
  # Each way needs its platform's headers, so a build has at most one.
  list(APPEND sources
    QVTKWebGPUSharedFrame.cxx)
  list(APPEND private_headers
    "${CMAKE_CURRENT_BINARY_DIR}/QVTKWebGPUSharedFrame.h")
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
    # OpenGL: memory that Vulkan, loaded at run time, allocates and exports as
    # a file descriptor.
    list(APPEND sources
      QVTKWebGPUSharedFrameOpenGL.cxx)
    list(APPEND private_headers
      QVTKWebGPUVulkan.h
      QVTKWebGPUVulkanAllocator.h)
    set(VTK_QTWEBGPU_SHARE_WITH_OPENGL ON)
  endif ()

  # Only the sources that include this header depend on the setting.
  configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/QVTKWebGPUSharedFrame.h.in"
    "${CMAKE_CURRENT_BINARY_DIR}/QVTKWebGPUSharedFrame.h")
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
vtk_module_link(VTK::GUISupportQtWebGPU PUBLIC ${qt_modules})
if (VTK_QTWEBGPU_USE_QRHIWIDGET)
  vtk_module_link(VTK::GUISupportQtWebGPU PRIVATE Qt6::GuiPrivate)
  if (APPLE)
    vtk_module_link(VTK::GUISupportQtWebGPU
      PRIVATE
        "-framework CoreFoundation"
        "-framework IOSurface"
        "-framework Metal")
  elseif (VTK_QTWEBGPU_SHARE_WITH_OPENGL)
    vtk_module_link(VTK::GUISupportQtWebGPU PRIVATE ${CMAKE_DL_LIBS})
  endif ()
endif ()

vtk_add_test_mangling(VTK::GUISupportQtWebGPU)
