vtk_add_test_cxx(vtkIOExodusCxxTests tests
  TestExodusAttributes.cxx,NO_VALID,NO_OUTPUT
  TestExodusIgnoreFileTime.cxx,NO_VALID,NO_OUTPUT
  TestExodusSideSets.cxx,NO_VALID,NO_OUTPUT
  TestMultiBlockExodusWrite.cxx
  TestExodusTetra15.cxx
  TestExodusWedge18.cxx
  TestExodusWedge21.cxx
  TestExodusWriterPartitioned.cxx,NO_VALID
  )

vtk_test_cxx_executable(vtkIOExodusCxxTests tests
  DISABLE_FLOATING_POINT_EXCEPTIONS
  RENDERING_FACTORY
  )
