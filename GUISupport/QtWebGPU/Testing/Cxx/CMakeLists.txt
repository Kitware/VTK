vtk_add_test_cxx(vtkGUISupportQtWebGPUCxxTests tests
  TestQVTKWebGPUWidget.cxx
  TestQVTKWebGPUWidgetWithDisabledInteractor.cxx
  )

vtk_add_test_cxx(vtkGUISupportQtWebGPUCxxTests tests
  NO_VALID
  TestQVTKWebGPUWidgetComposited.cxx
  TestQVTKWebGPUWidgetHiDPI.cxx
  TestQVTKWebGPUWidgetMultipleRenderers.cxx
  TestQVTKWebGPUWidgetPicking.cxx
  TestQVTKWebGPUWidgetSwapWindows.cxx
  )

vtk_add_test_cxx(vtkGUISupportQtWebGPUCxxTests tests
  --opengl
  TestQVTKWebGPUWidgetCompositedOpenGL,TestQVTKWebGPUWidgetComposited.cxx,NO_VALID)

# The composited widget test reads back the texture that Qt composites with
# the QRhi API, from Qt's private Gui module.
set(QT_NO_PRIVATE_MODULE_WARNING ON)
find_package("Qt${vtk_qt_major_version}" COMPONENTS Widgets GuiPrivate REQUIRED)

set(CMAKE_AUTOMOC 1)

vtk_test_cxx_executable(vtkGUISupportQtWebGPUCxxTests tests)

target_link_libraries(vtkGUISupportQtWebGPUCxxTests
  PRIVATE
    "Qt${vtk_qt_major_version}::Widgets"
    "Qt${vtk_qt_major_version}::GuiPrivate")

target_compile_definitions(vtkGUISupportQtWebGPUCxxTests PRIVATE QT_NO_KEYWORDS)
