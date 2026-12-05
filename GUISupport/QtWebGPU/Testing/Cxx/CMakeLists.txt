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

find_package("Qt${vtk_qt_major_version}" COMPONENTS Widgets REQUIRED)

# The composited widget test reads back the texture that Qt composites with
# the QRhi API, from Qt's private Gui module. Before Qt 6.9 the Gui package
# provides it; Qt 6.9 moved it to a package of its own.
set(QT_NO_PRIVATE_MODULE_WARNING ON)
if (NOT TARGET "Qt${vtk_qt_major_version}::GuiPrivate")
  find_package("Qt${vtk_qt_major_version}" COMPONENTS GuiPrivate REQUIRED)
endif ()

set(CMAKE_AUTOMOC 1)

vtk_test_cxx_executable(vtkGUISupportQtWebGPUCxxTests tests)

target_link_libraries(vtkGUISupportQtWebGPUCxxTests
  PRIVATE
    "Qt${vtk_qt_major_version}::Widgets"
    "Qt${vtk_qt_major_version}::GuiPrivate")

target_compile_definitions(vtkGUISupportQtWebGPUCxxTests PRIVATE QT_NO_KEYWORDS)
