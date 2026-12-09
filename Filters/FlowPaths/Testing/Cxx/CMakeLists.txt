vtk_add_test_cxx(vtkFiltersFlowPathsCxxTests tests
  TestBSPTree.cxx
  TestBSPTreeWithGhostArrays.cxx
  TestCellLocatorsLinearTransform.cxx,NO_DATA,NO_VALID,NO_OUTPUT
  TestEvenlySpacedStreamlines2D.cxx
  TestStreamTracer.cxx,NO_VALID
  TestStreamTracerSurface.cxx
  TestStreamSurface.cxx
  TestAMRInterpolatedVelocityField.cxx,NO_VALID
  TestParallelVectors.cxx
  TestParticleTracers.cxx,NO_VALID
  TestParticleTracerReinjection.cxx,NO_DATA,NO_VALID,NO_OUTPUT
  TestLagrangianIntegrationModel.cxx,NO_VALID
  TestLagrangianParticle.cxx,NO_VALID
  TestLagrangianParticleTracker.cxx
  TestLagrangianParticleTrackerWithGravity.cxx,NO_VALID
  TestLiutex.cxx,NO_DATA,NO_VALID,NO_OUTPUT
  TestLiutexCoreLines.cxx,NO_DATA,NO_VALID,NO_OUTPUT
  TestStreamTracerImplicitArray.cxx,NO_VALID
  TestVortexCore.cxx,NO_VALID
  TestVortexCorePolyhedra.cxx,NO_DATA,NO_VALID,NO_OUTPUT
  TestVectorFieldTopology.cxx
  TestVectorFieldTopologyAMR.cxx
  TestVectorFieldTopologyNoIterativeSeeding.cxx
  )

vtk_test_cxx_executable(vtkFiltersFlowPathsCxxTests tests
  DISABLE_FLOATING_POINT_EXCEPTIONS
  RENDERING_FACTORY
  )
