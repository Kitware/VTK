vtk_add_test_cxx(vtkGUISupportQtWebGPUCxxTests tests
  TestQVTKWebGPUWidget.cxx
  TestQVTKWebGPUWidgetWithDisabledInteractor.cxx
  )

# QVTKWebGPUWidget is a QRhiWidget or a QWidget, depending on how the module
# was built (VTK_QTWEBGPU_USE_QRHIWIDGET in vtkGUISupportQtWebGPUConfigure.h).
# Each has its own composited test, which skips itself with the other.
vtk_add_test_cxx(vtkGUISupportQtWebGPUCxxTests tests
  NO_VALID
  TestQVTKWebGPUWidgetComposited.cxx
  TestQVTKWebGPUWidgetCompositedFallback.cxx
  TestQVTKWebGPUWidgetHiDPI.cxx
  TestQVTKWebGPUWidgetMultipleRenderers.cxx
  TestQVTKWebGPUWidgetPicking.cxx
  TestQVTKWebGPUWidgetQtEvents.cxx
  TestQVTKWebGPUWidgetRenderBeforeShow.cxx
  TestQVTKWebGPUWidgetSwapWindows.cxx
  )
vtk_add_test_cxx(vtkGUISupportQtWebGPUCxxTests tests
  --opengl
  TestQVTKWebGPUWidgetCompositedOpenGL,TestQVTKWebGPUWidgetComposited.cxx,NO_VALID)

find_package("Qt${vtk_qt_major_version}" COMPONENTS Widgets REQUIRED)

# The QRhiWidget test reads back the texture that Qt composites with the QRhi
# API (rhi/qrhi.h), from Qt's private Gui module, and skips itself without that
# header. QRhiWidget appeared in Qt 6.7. Qt 6.9 moved private modules to
# packages of their own; before, the Gui package defines the target even when
# the private headers, in a versioned directory of the public ones, are not
# installed.
set(qt_test_private_libraries)
if (Qt${vtk_qt_major_version}_VERSION VERSION_GREATER_EQUAL "6.7")
  set(QT_NO_PRIVATE_MODULE_WARNING ON)
  if (Qt6_VERSION VERSION_GREATER_EQUAL "6.9")
    find_package(Qt6 QUIET OPTIONAL_COMPONENTS GuiPrivate)
    if (Qt6GuiPrivate_FOUND)
      list(APPEND qt_test_private_libraries
        Qt6::GuiPrivate)
    endif ()
  elseif (TARGET Qt6::GuiPrivate)
    get_target_property(_vtk_qtwebgpu_gui_includes
      Qt6::Gui INTERFACE_INCLUDE_DIRECTORIES)
    foreach (_vtk_qtwebgpu_include IN LISTS _vtk_qtwebgpu_gui_includes)
      if (EXISTS "${_vtk_qtwebgpu_include}/${Qt6_VERSION}/QtGui/rhi/qrhi.h")
        set(qt_test_private_libraries
          Qt6::GuiPrivate)
      endif ()
    endforeach ()
  endif ()
endif ()

# On Linux, the widget shares frames with OpenGL through memory that Vulkan
# allocates and Dawn imports; this checks the Vulkan and Dawn side, with the
# module's allocator, and skips itself unless Dawn runs on Vulkan.
set(_vtk_qtwebgpu_test_opaque_fd OFF)
if (UNIX AND NOT APPLE AND NOT ANDROID AND NOT EMSCRIPTEN)
  set(_vtk_qtwebgpu_test_opaque_fd ON)
  vtk_add_test_cxx(vtkGUISupportQtWebGPUCxxTests tests
    NO_VALID
    TestQVTKWebGPUOpaqueFD.cxx)
endif ()

set(CMAKE_AUTOMOC 1)

vtk_test_cxx_executable(vtkGUISupportQtWebGPUCxxTests tests)

target_link_libraries(vtkGUISupportQtWebGPUCxxTests
  PRIVATE
    "Qt${vtk_qt_major_version}::Widgets"
    ${qt_test_private_libraries})

if (_vtk_qtwebgpu_test_opaque_fd)
  # QVTKWebGPUVulkanAllocator.h is a private header of the module.
  target_include_directories(vtkGUISupportQtWebGPUCxxTests
    PRIVATE
      "${CMAKE_CURRENT_SOURCE_DIR}/../..")
  target_link_libraries(vtkGUISupportQtWebGPUCxxTests
    PRIVATE
      ${CMAKE_DL_LIBS})
endif ()

target_compile_definitions(vtkGUISupportQtWebGPUCxxTests PRIVATE QT_NO_KEYWORDS)
