option(VTK_BUILD_BODR_DATA_GENERATOR
  "If enabled, the test used to generate the vtkBlueObeliskDataInternal.h header will be built."
  OFF
)
mark_as_advanced(VTK_BUILD_BODR_DATA_GENERATOR)

if(VTK_BUILD_BODR_DATA_GENERATOR)
  add_executable(GenerateBlueObeliskHeader
    GenerateBlueObeliskHeader.cxx)
  target_link_libraries(GenerateBlueObeliskHeader
    PRIVATE
      VTK::DomainsChemistry)
  vtk_module_autolink(
    TARGETS GenerateBlueObeliskHeader
    MODULES VTK::DomainsChemistry)
  add_test(
    NAME    VTK::DomainsChemistry-GenerateBlueObeliskHeader
    COMMAND GenerateBlueObeliskHeader
            "${CMAKE_CURRENT_SOURCE_DIR}/../..")
endif()

# Tests that draw nothing.
vtk_add_test_cxx(vtkDomainsChemistryCxxTests tests
  TestMolecule.cxx,NO_VALID
  TestMoleculeToBondStickFilter.cxx,NO_VALID
  TestMoleculeToLines.cxx,NO_VALID
  TestPeriodicTable.cxx,NO_VALID
  TestPointSetToMoleculeFilter.cxx,NO_VALID
  TestProgrammableElectronicData.cxx,NO_VALID
  TestSimpleBondPerceiver.cxx,NO_VALID
  )

set(rendering_tests
  TestBallAndStick.cxx
  TestPDBBallAndStick.cxx
  TestBondColorModeDiscreteByAtom.cxx
  TestBondColorModeDiscreteByBondScalars.cxx
  TestBondColorModeDiscreteByBondColors.cxx
  TestBondColorModeSingleColor.cxx
  TestCompositeRender.cxx
  TestCustomArrayRadius.cxx
  TestFastRender.cxx
  TestLiquoriceSticks.cxx
  TestMoleculeIOLegacy.cxx
  TestMoleculeSelection.cxx,NO_VALID
  TestMoleculeMapperColors.cxx
  TestMoleculeMapperPropertyUpdate.cxx
  TestMultiCylinderOn.cxx
  TestMultiCylinderOff.cxx
  TestProteinRibbon.cxx
  TestVDWSpheres.cxx
  )

# The tests only talk to the mappers through their base classes, so each backend that is built
# runs the whole list. The backend is named because the order in which the libraries register
# their factories would otherwise pick it.
set(vtk_test_prefix "OpenGL-")
vtk_add_test_cxx(vtkDomainsChemistryCxxTests tests
  --vtk-factory-prefer RenderingBackend=OpenGL
  ${rendering_tests})
unset(vtk_test_prefix)

if (TARGET VTK::DomainsChemistryWebGPU)
  set(webgpu_rendering_tests ${rendering_tests})
  if (NOT VTK_USE_SLANG)
    # Without Slang a molecule is drawn by vtkWebGPUGlyph3DMapper, as it was before
    # vtkWebGPUMoleculeMapper. That mapper applies the opacity of the actor twice, and the
    # translucent atoms of this test are fainter than the baseline.
    list(REMOVE_ITEM webgpu_rendering_tests TestCompositeRender.cxx)
  endif ()
  set(vtk_test_prefix "WebGPU-")
  vtk_add_test_cxx(vtkDomainsChemistryCxxTests tests
    --vtk-factory-prefer RenderingBackend=WebGPU
    ${webgpu_rendering_tests})
  unset(vtk_test_prefix)
endif ()

vtk_test_cxx_executable(vtkDomainsChemistryCxxTests tests
  DISABLE_FLOATING_POINT_EXCEPTIONS
  RENDERING_FACTORY
  )

# On some machines this test takes 260ish seconds to complete, this allows for
# some extra time
if(NOT VTK_TEST_TIMEOUT_TestPDBBallAndStick)
  set(VTK_TEST_TIMEOUT_TestPDBBallAndStick 360)
endif()
set_tests_properties(VTK::DomainsChemistryCxx-OpenGL-TestPDBBallAndStick
    PROPERTIES TIMEOUT ${VTK_TEST_TIMEOUT_TestPDBBallAndStick}
               RUN_SERIAL ON)
if (TARGET VTK::DomainsChemistryWebGPU)
  set_tests_properties(VTK::DomainsChemistryCxx-WebGPU-TestPDBBallAndStick
      PROPERTIES TIMEOUT ${VTK_TEST_TIMEOUT_TestPDBBallAndStick}
                 RUN_SERIAL ON)
endif ()
