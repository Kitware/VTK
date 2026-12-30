# These measure what only the WebGPU mapper draws, so there is one backend to ask for. The
# tests of vtkMoleculeMapper in Domains/Chemistry compare both backends to the same baselines.
vtk_add_test_cxx(vtkDomainsChemistryWebGPUCxxTests tests
  --vtk-factory-prefer RenderingBackend=WebGPU
  TestWebGPUMoleculeMapper.cxx,NO_DATA,NO_VALID
  TestWebGPUMoleculeMapperGlyphs.cxx,NO_DATA,NO_VALID
  TestWebGPUMoleculeMapperHooks.cxx,NO_DATA,NO_VALID
  TestWebGPUMoleculeMapperSelection.cxx,NO_DATA,NO_VALID
  TestWebGPUMoleculeMapperShadows.cxx,NO_DATA,NO_VALID
  TestWebGPUMoleculeMapperUpdates.cxx,NO_DATA,NO_VALID)

vtk_test_cxx_executable(vtkDomainsChemistryWebGPUCxxTests tests
  RENDERING_FACTORY
  )

# A pipeline or a bind group that the device rejects is reported and the molecule is drawn
# with glyphs instead, so the pictures alone would not show it.
set_property(TEST
  VTK::DomainsChemistryWebGPUCxx-TestWebGPUMoleculeMapper
  VTK::DomainsChemistryWebGPUCxx-TestWebGPUMoleculeMapperGlyphs
  VTK::DomainsChemistryWebGPUCxx-TestWebGPUMoleculeMapperHooks
  VTK::DomainsChemistryWebGPUCxx-TestWebGPUMoleculeMapperSelection
  VTK::DomainsChemistryWebGPUCxx-TestWebGPUMoleculeMapperShadows
  VTK::DomainsChemistryWebGPUCxx-TestWebGPUMoleculeMapperUpdates
  APPEND PROPERTY FAIL_REGULAR_EXPRESSION "Validation error")
