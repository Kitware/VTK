set(classes
  QVTKWebGPUWidget)

include(vtkQt)
set(qt_components
  Widgets)

# QRhiWidget appeared in Qt 6.7.
if (vtk_qt_major_version VERSION_LESS "6")
  message(FATAL_ERROR
    "QVTKWebGPUWidget is a QRhiWidget and needs Qt 6.7 or newer; VTK is using Qt ${vtk_qt_major_version}.")
endif ()

vtk_module_find_package(
  PACKAGE "Qt${vtk_qt_major_version}"
  VERSION 6.7
  COMPONENTS ${qt_components}
  FORWARD_VERSION_REQ MINOR
  VERSION_VAR "Qt${vtk_qt_major_version}_VERSION")

# The QRhi API (rhi/qrhi.h) that hands textures to the QRhiWidget is only
# semi-public: it comes with Qt's private Gui module, with compatibility kept
# within a minor release only. Qt 6.9 split private modules into packages of
# their own. Qt warns about every use of a private module; this one is known.
set(QT_NO_PRIVATE_MODULE_WARNING ON)
if (NOT TARGET "Qt${vtk_qt_major_version}::GuiPrivate")
  vtk_module_find_package(PRIVATE_IF_SHARED
    PACKAGE "Qt${vtk_qt_major_version}"
    COMPONENTS GuiPrivate)
endif ()

set(sources)
set(private_headers)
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

set(CMAKE_AUTOMOC 1)

vtk_module_add_module(VTK::GUISupportQtWebGPU
  CLASSES ${classes}
  SOURCES ${sources}
  PRIVATE_HEADERS ${private_headers})

foreach(_qt_comp IN LISTS qt_components)
  list(APPEND qt_modules "Qt${vtk_qt_major_version}::${_qt_comp}")
endforeach()

vtk_module_definitions(VTK::GUISupportQtWebGPU PRIVATE QT_NO_KEYWORDS)
vtk_module_link(VTK::GUISupportQtWebGPU PUBLIC ${qt_modules})
vtk_module_link(VTK::GUISupportQtWebGPU PRIVATE "Qt${vtk_qt_major_version}::GuiPrivate")
if (APPLE)
  vtk_module_link(VTK::GUISupportQtWebGPU
    PRIVATE
      "-framework CoreFoundation"
      "-framework IOSurface"
      "-framework Metal")
endif ()

vtk_add_test_mangling(VTK::GUISupportQtWebGPU)
