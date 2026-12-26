if (NOT DEFINED VTK_INSTALL_PYTHON_EXES)
  option(VTK_INSTALL_PYTHON_EXES "Install vtkpython and pvtkpython" ON)
  mark_as_advanced(VTK_INSTALL_PYTHON_EXES)
endif ()

# Set up rpaths
set(CMAKE_BUILD_RPATH_USE_ORIGIN 1)
if (UNIX)
  file(RELATIVE_PATH vtkpython_relpath
    "/prefix/${CMAKE_INSTALL_BINDIR}"
    "/prefix/${CMAKE_INSTALL_LIBDIR}")
  if (APPLE)
    set(vtkpython_rpath_prefix
      "@executable_path")
  else ()
    set(vtkpython_rpath_prefix
      "$ORIGIN")
  endif ()

  list(APPEND CMAKE_INSTALL_RPATH
    "${vtkpython_rpath_prefix}/${vtkpython_relpath}")
endif ()

# The interpreters are not supported in wheel builds, so skip them.
if (NOT VTK_WHEEL_BUILD)
  add_executable(vtkpython)
  target_sources(vtkpython
    PRIVATE
      vtkpython.rc
      vtkPythonAppInit.cxx)
  target_link_libraries(vtkpython
    PRIVATE
      VTK::WrappingPythonCore
      VTK::PythonInterpreter
      VTK::Python
      VTK::vtkpythonmodules
      VTK::vtksys)
  add_executable(VTK::vtkpython ALIAS vtkpython)
  if (VTK_INSTALL_PYTHON_EXES)
    install(
      TARGETS     vtkpython
      EXPORT      VTKPython
      DESTINATION "${CMAKE_INSTALL_BINDIR}")
  endif ()

  if (TARGET VTK::ParallelMPI)
    add_executable(pvtkpython)
    target_sources(pvtkpython
      PRIVATE
        vtkPythonAppInit.cxx)
    target_compile_definitions(pvtkpython
      PRIVATE
        VTK_COMPILED_USING_MPI)
    target_link_libraries(pvtkpython
      PRIVATE
        VTK::WrappingPythonCore
        VTK::PythonInterpreter
        VTK::ParallelMPI
        VTK::Python
        VTK::mpi
        VTK::vtkpythonmodules)
    add_executable(VTK::pvtkpython ALIAS pvtkpython)
    if (VTK_INSTALL_PYTHON_EXES)
      install(
        TARGETS     pvtkpython
        EXPORT      VTKPython
        DESTINATION "${CMAKE_INSTALL_BINDIR}")
    endif ()
  endif ()
endif ()

# goes in __init__.py for when vtkmodules is BUILD_STATIC
set(_vtkmodules_static_import "_load_vtkmodules_static()")
if (BUILD_SHARED_LIBS)
    string(PREPEND _vtkmodules_static_import "#")
endif ()

set(_vtkmodules_all)
set(_vtk_python_imports)
set(_vtk_python_library_names)
foreach (_vtk_python_module IN LISTS vtk_python_wrapped_modules)
  get_property(_vtk_python_library_name
    TARGET    "${_vtk_python_module}"
    PROPERTY  "INTERFACE_vtk_module_library_name")
  list(APPEND _vtk_python_library_names
    "${_vtk_python_library_name}")
  string(APPEND _vtkmodules_all
    "    \'${_vtk_python_library_name}\',\n")
  string(APPEND _vtk_python_imports
    "from .${_vtk_python_library_name} import *\n")
endforeach ()

# For vtk.py: the wrapped modules that implement each wrapped module.
set(_vtk_python_implementations)
foreach (_vtk_python_module IN LISTS vtk_python_wrapped_modules)
  get_property(_vtk_python_implementer_name
    TARGET    "${_vtk_python_module}"
    PROPERTY  "INTERFACE_vtk_module_library_name")
  get_property(_vtk_python_module_implements
    TARGET    "${_vtk_python_module}"
    PROPERTY  "INTERFACE_vtk_module_implements")
  foreach (_vtk_python_implemented IN LISTS _vtk_python_module_implements)
    if (NOT _vtk_python_implemented IN_LIST vtk_python_wrapped_modules)
      continue ()
    endif ()
    get_property(_vtk_python_implemented_name
      TARGET    "${_vtk_python_implemented}"
      PROPERTY  "INTERFACE_vtk_module_library_name")
    if (_vtk_python_implemented_name STREQUAL _vtk_python_implementer_name)
      continue ()
    endif ()
    list(APPEND "_vtk_python_implementations_${_vtk_python_implemented_name}"
      "${_vtk_python_implementer_name}")
  endforeach ()
endforeach ()
foreach (_vtk_python_library_name IN LISTS _vtk_python_library_names)
  if (NOT DEFINED "_vtk_python_implementations_${_vtk_python_library_name}")
    continue ()
  endif ()
  list(JOIN "_vtk_python_implementations_${_vtk_python_library_name}" "', '"
    _vtk_python_implementers)
  string(APPEND _vtk_python_implementations
    "    '${_vtk_python_library_name}': ['${_vtk_python_implementers}'],\n")
endforeach ()

set(_vtk_python_files)
foreach (_vtk_module IN LISTS vtk_modules)
  _vtk_module_get_module_property("${_vtk_module}"
    PROPERTY "python_modules"
    VARIABLE _vtk_module_python_files)
  list(APPEND _vtk_python_files
    ${_vtk_module_python_files})
endforeach()

configure_file(
  "${CMAKE_CURRENT_SOURCE_DIR}/vtkmodules/generate_pyi.py"
  "${CMAKE_BINARY_DIR}/${VTK_PYTHON_SITE_PACKAGES_SUFFIX}/vtkmodules/generate_pyi.py"
  COPYONLY)
list(APPEND _vtk_python_files
  "${CMAKE_BINARY_DIR}/${VTK_PYTHON_SITE_PACKAGES_SUFFIX}/vtkmodules/generate_pyi.py")

# Writes the table of names for `vtk.py` (see below). It is only used while
# building, so it is not installed.
configure_file(
  "${CMAKE_CURRENT_SOURCE_DIR}/vtkmodules/generate_vtk_names.py"
  "${CMAKE_BINARY_DIR}/${VTK_PYTHON_SITE_PACKAGES_SUFFIX}/vtkmodules/generate_vtk_names.py"
  COPYONLY)
list(APPEND _vtk_python_files
  "${CMAKE_BINARY_DIR}/${VTK_PYTHON_SITE_PACKAGES_SUFFIX}/vtkmodules/generate_vtk_names.py")

if (BUILD_SHARED_LIBS)
  install(
    FILES       "${CMAKE_BINARY_DIR}/${VTK_PYTHON_SITE_PACKAGES_SUFFIX}/vtkmodules/generate_pyi.py"
    DESTINATION "${VTK_PYTHON_SITE_PACKAGES_SUFFIX}/vtkmodules"
    COMPONENT   "python")
endif ()

set(python_files
  vtk.py.in
  vtkmodules/__init__.py.in
  vtkmodules/all.py.in
  vtkmodules/gtk/GtkGLExtVTKRenderWindow.py
  vtkmodules/gtk/GtkGLExtVTKRenderWindowInteractor.py
  vtkmodules/gtk/GtkVTKRenderWindow.py
  vtkmodules/gtk/GtkVTKRenderWindowInteractor.py
  vtkmodules/gtk/__init__.py
  vtkmodules/numpy_interface/__init__.py
  vtkmodules/numpy_interface/_vtk_array_mixin.py
  vtkmodules/numpy_interface/array_overrides.py
  vtkmodules/numpy_interface/vtk_affine_array.py
  vtkmodules/numpy_interface/vtk_aos_array.py
  vtkmodules/numpy_interface/vtk_constant_array.py
  vtkmodules/numpy_interface/vtk_none_array.py
  vtkmodules/numpy_interface/vtk_partitioned_array.py
  vtkmodules/numpy_interface/vtk_soa_array.py
  vtkmodules/numpy_interface/vtk_implicit_array.py
  vtkmodules/numpy_interface/vtk_strided_array.py
  vtkmodules/numpy_interface/vtk_indexed_array.py
  vtkmodules/numpy_interface/vtk_composite_array.py
  vtkmodules/numpy_interface/vtk_structured_point_array.py
  vtkmodules/numpy_interface/utils.py
  vtkmodules/numpy_interface/algorithms.py
  vtkmodules/numpy_interface/dataset_adapter.py
  vtkmodules/numpy_interface/internal_algorithms.py
  vtkmodules/numpy_interface/numpy_algorithms.py
  vtkmodules/qt/QVTKRenderWindowInteractor.py
  vtkmodules/qt/__init__.py
  vtkmodules/test/BlackBox.py
  vtkmodules/test/ErrorObserver.py
  vtkmodules/test/Testing.py
  vtkmodules/test/rtImageTest.py
  vtkmodules/test/__init__.py
  vtkmodules/tk/__init__.py
  vtkmodules/tk/vtkLoadPythonTkWidgets.py.in
  vtkmodules/tk/vtkTkImageViewerWidget.py
  vtkmodules/tk/vtkTkPhotoImage.py
  vtkmodules/tk/vtkTkRenderWidget.py
  vtkmodules/tk/vtkTkRenderWindowInteractor.py
  vtkmodules/util/__init__.py
  vtkmodules/util/camera.py
  vtkmodules/util/colors.py
  vtkmodules/util/color_transfer_function.py
  vtkmodules/util/rendering_colors.py
  vtkmodules/util/data_array_selection.py
  vtkmodules/util/data_model.py
  vtkmodules/util/dlpack_support.py
  vtkmodules/util/execution_model.py
  vtkmodules/util/functions.py
  vtkmodules/util/graph.py
  vtkmodules/util/implicit_functions.py
  vtkmodules/util/information.py
  vtkmodules/util/keys.py
  vtkmodules/util/lookup_table.py
  vtkmodules/util/matrix.py
  vtkmodules/util/misc.py
  vtkmodules/util/molecule.py
  vtkmodules/util/selection.py
  vtkmodules/util/string_array.py
  vtkmodules/util/variant_array.py
  vtkmodules/util/widgets.py
  vtkmodules/util/numpy_support.py
  vtkmodules/util/views_scivis.py
  vtkmodules/util/xarray_support.py
  vtkmodules/util/pickle_support.py
  vtkmodules/util/vtkAlgorithm.py
  vtkmodules/util/vtkWebGPUVolumeMapper.py
  vtkmodules/util/vtkMapper.py
  vtkmodules/util/vtkConstants.py
  vtkmodules/util/vtkImageExportToArray.py
  vtkmodules/util/vtkImageImportFromArray.py
  vtkmodules/util/vtkMethodParser.py
  vtkmodules/util/vtkVariant.py
  vtkmodules/util/webgpu.py
  vtkmodules/wx/__init__.py
  vtkmodules/wx/wxVTKRenderWindow.py
  vtkmodules/wx/wxVTKRenderWindowInteractor.py)

foreach (python_file IN LISTS python_files)
  # add submodules that don't begin with "_" to _vtkmodules_all
  if (python_file MATCHES "^vtkmodules\/([A-Za-z][A-Za-z0-9_]*)(\/__init__)?[.]py")
    string(APPEND _vtkmodules_all "    \'${CMAKE_MATCH_1}\',\n")
  endif ()
endforeach ()

set(_vtk_python_depends_args)
if (CMAKE_VERSION VERSION_GREATER_EQUAL "3.27")
  list(APPEND _vtk_python_depends_args
    DEPENDS_EXPLICIT_ONLY)
endif ()

# used by vtkLoadPythonTkWidgets.py.in
set(_renderingtk_output_name "vtkRenderingTk")
if (TARGET VTK::RenderingTk)
  get_target_property(_renderingtk_output_name VTK::RenderingTk OUTPUT_NAME)
endif ()

set(python_copied_modules)
foreach (python_file IN LISTS python_files)
  set(output_python_file
    "${CMAKE_BINARY_DIR}/${VTK_PYTHON_SITE_PACKAGES_SUFFIX}/${python_file}")
  if (python_file MATCHES "\\.in$")
    string(REPLACE ".in" "" output_python_file "${output_python_file}")
    configure_file(
      "${python_file}"
      "${output_python_file}"
      @ONLY)
  else ()
    add_custom_command(
      OUTPUT  "${output_python_file}"
      DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/${python_file}"
      COMMAND "${CMAKE_COMMAND}" -E copy_if_different
              "${CMAKE_CURRENT_SOURCE_DIR}/${python_file}"
              "${output_python_file}"
      COMMENT "Copying ${python_file} to the binary directory"
      ${_vtk_python_depends_args})
  endif ()
  if (BUILD_SHARED_LIBS)
    get_filename_component(python_file_directory "${python_file}" DIRECTORY)
    install(
      FILES       "${output_python_file}"
      DESTINATION "${VTK_PYTHON_SITE_PACKAGES_SUFFIX}/${python_file_directory}"
      COMPONENT   "python")
  endif ()
  list(APPEND python_copied_modules
    "${output_python_file}")
endforeach ()

set(vtk_build_paths_module
  "${CMAKE_BINARY_DIR}/${VTK_PYTHON_SITE_PACKAGES_SUFFIX}/vtkmodules/_build_paths.py")
if (WIN32)
  set(vtk_config_dll_paths)
  get_property(vtk_is_multi_config GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
  if (BUILD_SHARED_LIBS AND vtk_is_multi_config)
    # `vtkmodules` only finds `bin`, but multi-config build trees put VTK's DLLs
    # in a per-config subdirectory.
    foreach (vtk_config IN LISTS CMAKE_CONFIGURATION_TYPES)
      list(APPEND vtk_config_dll_paths "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/${vtk_config}")
    endforeach ()
  endif ()
  if (VTK_DLL_PATHS OR vtk_config_dll_paths)
    foreach (vtk_dll_paths IN ITEMS VTK_DLL_PATHS vtk_config_dll_paths)
      set(${vtk_dll_paths}_python)
      foreach (vtk_dll_path IN LISTS ${vtk_dll_paths})
        file(TO_NATIVE_PATH "${vtk_dll_path}" vtk_dll_path_native)
        string(APPEND ${vtk_dll_paths}_python
          "    r'${vtk_dll_path_native}',\n")
      endforeach ()
    endforeach ()
    file(WRITE "${vtk_build_paths_module}"
      "paths = [\n${VTK_DLL_PATHS_python}${vtk_config_dll_paths_python}]\n")
    # Add the file to the zip only if required in the install tree.
    if (VTK_DLL_PATHS AND NOT VTK_RELOCATABLE_INSTALL AND NOT VTK_UNIFIED_INSTALL_TREE)
      list(APPEND _vtk_python_files
        "${vtk_build_paths_module}")
      # The per-config directories exist only in the build tree.
      set(vtk_install_paths_module "${CMAKE_CURRENT_BINARY_DIR}/_build_paths.py")
      file(WRITE "${vtk_install_paths_module}"
        "paths = [\n${VTK_DLL_PATHS_python}]\n")
      install(
        FILES       "${vtk_install_paths_module}"
        DESTINATION "${VTK_PYTHON_SITE_PACKAGES_SUFFIX}/vtkmodules"
        COMPONENT   "python")
    endif ()
  elseif (EXISTS "${vtk_build_paths_module}")
    file(REMOVE "${vtk_build_paths_module}")
  endif ()
endif ()

list(APPEND _vtk_python_files
  ${python_copied_modules})

set(_vtk_python_zip)
if (NOT BUILD_SHARED_LIBS)
  set(_vtk_python_zip "${CMAKE_BINARY_DIR}/${VTK_PYTHON_SITE_PACKAGES_SUFFIX}/_vtk.zip")
  add_custom_command(
    OUTPUT            "${_vtk_python_zip}"
    COMMAND           ${CMAKE_COMMAND} -E tar "cfv"
                      "${_vtk_python_zip}" --format=zip ${_vtk_python_files}
    DEPENDS           ${_vtk_python_files}
    WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/${VTK_PYTHON_SITE_PACKAGES_SUFFIX}"
    COMMENT           "Creating _vtk.zip Python modules archive"
    ${_vtk_python_depends_args})
  install(
    FILES       "${_vtk_python_zip}"
    DESTINATION "${VTK_PYTHON_SITE_PACKAGES_SUFFIX}/"
    COMPONENT   "python")
endif ()

if (NOT VTK_ABI_NAMESPACE_NAME STREQUAL "<DEFAULT>" AND NOT DEFINED ENV{CI})
  message(WARNING "Wrappings::Python ABI does not not support the VTK_ABI_NAMESPACE_NAME "
                  "and the symbols will not be mangled.")
endif ()

add_custom_target(vtk_python_copy ALL
  DEPENDS
    ${python_copied_modules}
    ${_vtk_python_zip})

# The table of names that lets `vtk.py` import lazily. Building it imports
# every wrapped module, and a module that cannot be imported fails the build.
# Skip it when the modules cannot be imported at build time at all. Without
# it, `vtk.py` imports everything up front.
if (BUILD_SHARED_LIBS AND
    NOT CMAKE_CROSSCOMPILING AND
    NOT "DISABLE" IN_LIST vtk_python_interpreter_args)
  set(_vtk_names_module_targets)
  if (TARGET VTK::vtkpython)
    set(_vtk_names_python "$<TARGET_FILE:VTK::vtkpython>")
    list(APPEND _vtk_names_module_targets VTK::vtkpython)
  else ()
    set(_vtk_names_python "${Python3_EXECUTABLE}")
  endif ()
  foreach (_vtk_python_library_name IN LISTS _vtk_python_library_names)
    if (TARGET "Py${_vtk_python_library_name}Python")
      list(APPEND _vtk_names_module_targets "Py${_vtk_python_library_name}Python")
    endif ()
  endforeach ()
  set(_vtk_names_file
    "${CMAKE_BINARY_DIR}/${VTK_PYTHON_SITE_PACKAGES_SUFFIX}/vtkmodules/_vtk_names.py")
  add_custom_command(
    OUTPUT  "${_vtk_names_file}"
    COMMAND ${_vtk_names_python} # Do not quote; may contain arguments.
            -m vtkmodules.generate_vtk_names
            -o "${_vtk_names_file}"
            ${_vtk_python_library_names}
    WORKING_DIRECTORY
            "${CMAKE_BINARY_DIR}/${VTK_PYTHON_SITE_PACKAGES_SUFFIX}"
    DEPENDS ${_vtk_names_module_targets}
            "${CMAKE_CURRENT_SOURCE_DIR}/vtkmodules/generate_vtk_names.py"
            vtk_python_copy
    COMMENT "Creating the name table for the vtk module"
    ${_vtk_python_depends_args})
  add_custom_target(vtk_python_names ALL
    DEPENDS "${_vtk_names_file}")
  install(
    FILES       "${_vtk_names_file}"
    DESTINATION "${VTK_PYTHON_SITE_PACKAGES_SUFFIX}/vtkmodules"
    COMPONENT   "python")
endif ()

if (VTK_BUILD_TESTING)
  add_subdirectory(Testing)
endif ()
