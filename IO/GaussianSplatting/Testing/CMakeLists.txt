vtk_module_test_data(
  Data/GaussianSplatting/bicycle_small.splat
  Data/GaussianSplatting/empty.splat
  Data/GaussianSplatting/invalid.splat
  Data/GaussianSplatting/bonsai.spz
  Data/GaussianSplatting/hornedlizard_small_d0.spz
  Data/GaussianSplatting/hornedlizard_small_d1.spz
  Data/GaussianSplatting/hornedlizard_small_d2.spz
  Data/GaussianSplatting/hornedlizard_small_d3.spz
  Data/GaussianSplatting/invalid_spz_gzip_corrupted.spz
  Data/GaussianSplatting/invalid_spz_gzip_truncated.spz
  Data/GaussianSplatting/invalid_spz_magic.spz
  Data/GaussianSplatting/invalid_spz_version.spz
)

if (NOT vtk_testing_cxx_disabled)
  add_subdirectory(Cxx)
endif ()
