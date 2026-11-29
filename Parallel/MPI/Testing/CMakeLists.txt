vtk_module_test_data(
  Data/ironProt.vtk)

add_subdirectory(Cxx)

if (VTK_WRAP_PYTHON)
  add_subdirectory(Python)
endif ()
