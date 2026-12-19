set(classes
  vtkSPZReader
  vtkSplatReader)

vtk_module_add_module(VTK::IOGaussianSplatting
  CLASSES ${classes})
vtk_add_test_mangling(VTK::IOGaussianSplatting)
