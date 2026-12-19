vtk_add_test_cxx(vtkSerializationManagerCxxTests tests
  TestDynamic.cxx,NO_DATA,NO_VALID
  TestExportToBytes.cxx,NO_DATA,NO_VALID
  TestInvoke.cxx,NO_VALID
  TestInvokeNull.cxx,NO_DATA,NO_VALID
  TestSession.cxx,NO_DATA
  TestUpdateObjectFromState.cxx,NO_DATA,NO_VALID
  TestUpdateStateFromObject.cxx,NO_DATA,NO_VALID
  TestUpdateStatesFromObjects.cxx,NO_DATA,NO_VALID
  )
vtk_test_cxx_executable(vtkSerializationManagerCxxTests tests)
