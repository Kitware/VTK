set(vtk_nodejs_min_version "24.0.1")
find_package(NodeJS "${vtk_nodejs_min_version}" REQUIRED)
set(_vtk_testing_nodejs_exe "${NodeJS_INTERPRETER}")

set(_vtk_node_args)
if (${NodeJS_VERSION} VERSION_LESS "25.0.0")
  # Remove this after https://gitlab.kitware.com/vtk/vtk/-/issues/19675 is closed
  list(APPEND _vtk_node_args
    --experimental-wasm-jspi)
endif ()
if (CMAKE_HOST_WIN32)
  list(APPEND _vtk_node_args
    --import "file://$<TARGET_FILE:VTK::WebAssembly>")
else ()
  list(APPEND _vtk_node_args
    --import "$<TARGET_FILE:VTK::WebAssembly>")
endif ()
vtk_add_test_module_javascript_node(
  testArrays.mjs
  testBindRenderWindow.mjs
  testBlobs.mjs
  testFactories.mjs
  testInitialize.mjs,NO_DATA
  testInvoke.mjs
  testNull.mjs
  testOSMesaRenderWindowPatch.mjs
  testSkipProperty.mjs
  testStates.mjs
  testStandaloneInterface.mjs)

# Volume mapper factory overrides and serialization need both implementations.
if (TARGET VTK::RenderingVolumeOpenGL2 AND TARGET VTK::RenderingVolumeWebGPU)
  vtk_add_test_module_javascript_node(
    testVolumeMappers.mjs,NO_DATA)
endif ()
