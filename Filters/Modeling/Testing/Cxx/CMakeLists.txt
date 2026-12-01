vtk_add_test_cxx(vtkFiltersModelingCxxTests tests
  TestButterflyScalars.cxx
  TestDijkstraGraphGeodesicPath.cxx,NO_DATA,NO_VALID,NO_OUTPUT
  TestLinearCellExtrusion.cxx
  TestNamedColorsIntegration.cxx
  TestPolyDataPointSampler.cxx
  TestRotationalExtrusionQuads.cxx
  TestRotationalExtrusionQuadsMultiBlock.cxx
  TestRotationalExtrusion.cxx
  TestRotationalExtrusion2.cxx
  TestRotationalExtrusionVolume.cxx
  TestRotationalExtrusionVolume2.cxx
  TestRotationalExtrusionAMR.cxx
  TestRuledSurfaceFilterPointWalkOnSpline.cxx,NO_DATA,NO_VALID,NO_OUTPUT
  TestSelectEnclosedPoints.cxx
  TestVolumeOfRevolutionFilter.cxx
  UnitTestBandedPolyDataContourFilterNaN.cxx,NO_DATA,NO_VALID,NO_OUTPUT
  UnitTestCollisionDetectionFilter.cxx,NO_DATA,NO_VALID,NO_OUTPUT
  UnitTestHausdorffDistancePointSetFilter.cxx,NO_DATA,NO_VALID,NO_OUTPUT
  UnitTestSubdivisionFilters.cxx,NO_DATA,NO_VALID,NO_OUTPUT
  )
vtk_add_test_cxx(vtkFiltersModelingCxxTests tests
  TestCollisionDetectionAllContacts,TestCollisionDetection.cxx 0)
vtk_add_test_cxx(vtkFiltersModelingCxxTests tests
  TestCollisionDetectionFirstContact,TestCollisionDetection.cxx 1)
vtk_add_test_cxx(vtkFiltersModelingCxxTests tests
  TestCollisionDetectionHalfContacts,TestCollisionDetection.cxx 2)

vtk_test_cxx_executable(vtkFiltersModelingCxxTests tests
  DISABLE_FLOATING_POINT_EXCEPTIONS
  RENDERING_FACTORY
  )
