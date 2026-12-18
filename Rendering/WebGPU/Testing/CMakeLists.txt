if (NOT vtk_testing_cxx_disabled)
  vtk_module_test_data(
    Data/AMR/amr_rg.vth
    Data/AMR/amr_rg/,REGEX:.*
    Data/beach.jpg
    Data/HTG/shell_3d.htg
  )

  add_subdirectory(Cxx)
endif ()

if (VTK_WRAP_PYTHON)

  vtk_module_test_data(
    Data/wgsl/TestMultiply.wgsl
  )

  add_subdirectory(Python)
endif ()
