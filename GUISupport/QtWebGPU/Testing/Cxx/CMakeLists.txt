vtk_add_test_cxx(vtkGUISupportQtWebGPUCxxTests tests
  TestQVTKWebGPUWidget.cxx
  TestQVTKWebGPUWidgetWithDisabledInteractor.cxx
  )

vtk_add_test_cxx(vtkGUISupportQtWebGPUCxxTests tests
  NO_VALID
  TestQVTKWebGPUWidgetHiDPI.cxx
  TestQVTKWebGPUWidgetMultipleRenderers.cxx
  TestQVTKWebGPUWidgetPicking.cxx
  TestQVTKWebGPUWidgetSwapWindows.cxx
  )

find_package("Qt${vtk_qt_major_version}" COMPONENTS Widgets REQUIRED)
set(qt_test_libraries
  "Qt${vtk_qt_major_version}::Widgets")

# QVTKWebGPUWidget is a QRhiWidget or a QWidget, depending on how the module
# was built (VTK_QTWEBGPU_USE_QRHIWIDGET); each has its own composited test.
get_property(_vtk_qtwebgpu_use_qrhiwidget GLOBAL
  PROPERTY _vtk_qtwebgpu_use_qrhiwidget)
if (_vtk_qtwebgpu_use_qrhiwidget)
  vtk_add_test_cxx(vtkGUISupportQtWebGPUCxxTests tests
    NO_VALID
    TestQVTKWebGPUWidgetComposited.cxx)
  vtk_add_test_cxx(vtkGUISupportQtWebGPUCxxTests tests
    --opengl
    TestQVTKWebGPUWidgetCompositedOpenGL,TestQVTKWebGPUWidgetComposited.cxx,NO_VALID)

  # The QRhiWidget test reads back the texture that Qt composites with the QRhi
  # API, from Qt's private Gui module. Before Qt 6.9 the Gui package provides
  # it; Qt 6.9 moved it to a package of its own.
  set(QT_NO_PRIVATE_MODULE_WARNING ON)
  if (NOT TARGET "Qt${vtk_qt_major_version}::GuiPrivate")
    find_package("Qt${vtk_qt_major_version}" COMPONENTS GuiPrivate REQUIRED)
  endif ()
  list(APPEND qt_test_libraries
    "Qt${vtk_qt_major_version}::GuiPrivate")

  # On Linux, the widget shares frames with OpenGL through memory that Vulkan
  # allocates and Dawn imports; this checks the Vulkan and Dawn side.
  if (VTK_USE_DAWN_WEBGPU AND UNIX AND NOT APPLE AND NOT ANDROID AND NOT EMSCRIPTEN)
    vtk_add_test_cxx(vtkGUISupportQtWebGPUCxxTests tests
      NO_VALID
      TestQVTKWebGPUOpaqueFD.cxx)
    list(APPEND qt_test_libraries
      ${CMAKE_DL_LIBS})
  endif ()
else ()
  vtk_add_test_cxx(vtkGUISupportQtWebGPUCxxTests tests
    NO_VALID
    TestQVTKWebGPUWidgetCompositedFallback.cxx)
endif ()

set(CMAKE_AUTOMOC 1)

vtk_test_cxx_executable(vtkGUISupportQtWebGPUCxxTests tests)

target_link_libraries(vtkGUISupportQtWebGPUCxxTests
  PRIVATE
    ${qt_test_libraries})

target_compile_definitions(vtkGUISupportQtWebGPUCxxTests PRIVATE QT_NO_KEYWORDS)
