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
  if (NOT TARGET "Qt${vtk_qt_major_version}::GuiPrivate")
    message(FATAL_ERROR
      "VTK_QTWEBGPU_USE_QRHIWIDGET needs Qt's private Gui module, which was not "
      "found. Install it (some distributions package it separately, for instance "
      "as qt6-base-private-dev), or turn VTK_QTWEBGPU_USE_QRHIWIDGET off to build "
      "QVTKWebGPUWidget as a QWidget that reads every image back to the CPU.")
  endif ()

  if (APPLE)
    # Shares each image with Qt's Metal device through an IOSurface.
    list(APPEND sources
      QVTKWebGPUMetalTexture.mm)
    list(APPEND private_headers
      QVTKWebGPUMetalTexture.h)
    if (VTK_REQUIRED_OBJCXX_FLAGS)
      set_source_files_properties(QVTKWebGPUMetalTexture.mm
        PROPERTIES COMPILE_FLAGS "${VTK_REQUIRED_OBJCXX_FLAGS}")
    endif ()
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
vtk_module_link(VTK::GUISupportQtWebGPU PUBLIC ${qt_modules})
if (VTK_QTWEBGPU_USE_QRHIWIDGET)
  vtk_module_link(VTK::GUISupportQtWebGPU PRIVATE "Qt${vtk_qt_major_version}::GuiPrivate")
  if (APPLE)
    vtk_module_link(VTK::GUISupportQtWebGPU
      PRIVATE
        "-framework CoreFoundation"
        "-framework IOSurface"
        "-framework Metal")
  endif ()
endif ()

vtk_add_test_mangling(VTK::GUISupportQtWebGPU)
