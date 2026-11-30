# This is an alternative  way to add a named test that uses a common executable
# Use this if it does not require MPI

set(TEMP "${_vtk_build_TEST_OUTPUT_DATA_DIRECTORY}")

vtk_add_test_cxx(vtkIOImportCxxTests tests
  OBJImporter-TwoTrianglesWithNegativeIndices,TestOBJImporter.cxx
    DATA{../Data/Input/TwoTrianglesWithNegativeIndices.obj}
    DATA{../Data/Input/TwoTrianglesWithNegativeIndices.mtl}
    DATA{../Data/Input/noise.png}
)

vtk_add_test_cxx(vtkIOImportCxxTests tests
  OBJImport-SolidAndTextured,TestOBJImporter.cxx
    DATA{../Data/Input/cube-scene.obj}
    DATA{../Data/Input/cube-scene.mtl}
    DATA{../Data/Input/noise.png}
)

vtk_add_test_cxx(vtkIOImportCxxTests tests
  OBJImport-Stream,TestOBJImporterStream.cxx
    DATA{../Data/Input/cube-scene.obj}
    DATA{../Data/Input/cube-scene.mtl}
    noise.png
    DATA{../Data/Input/noise.png}
)

vtk_add_test_cxx(vtkIOImportCxxTests tests
  3DSImport-Stream,Test3DSImporterStream.cxx
    DATA{../../../../Testing/Data/iflamigm.3ds}
    33
)

vtk_add_test_cxx(vtkIOImportCxxTests tests
  OBJImport-mtllib-texturepath,TestOBJImporter.cxx
    DATA{../Data/Input/cube-scene.obj}
)

vtk_add_test_cxx(vtkIOImportCxxTests tests
  OBJImport-MixedOrder1,TestOBJImporter.cxx
    DATA{../Data/Input/boxes_2.obj}
    DATA{../Data/Input/boxes_2.obj.mtl}
    DATA{../Data/Input/flare.jpg}
)

vtk_add_test_cxx(vtkIOImportCxxTests tests
  OBJImport-NoMTL,TestOBJImporter.cxx
    DATA{../Data/Input/boxes_3_no_mtl.obj}
    DATA{../Data/Input/boxes_2.obj.mtl}
    DATA{../Data/Input/flare.jpg}
)

vtk_add_test_cxx(vtkIOImportCxxTests tests
  OBJImport-MTLwithoutTextureFile,TestOBJImporter.cxx
    DATA{../Data/Input/boxes_4_mtl_no_texture.obj}
    DATA{../Data/Input/boxes_4_mtl_no_texture.obj.mtl}
)

vtk_add_test_cxx(vtkIOImportCxxTests tests
  TestOBJImporter-DuplicateMaps,TestOBJImporter.cxx
    DATA{../Data/Input/TestOBJImporter.obj}
    DATA{../Data/Input/TestOBJImporter.mtl}
    DATA{../Data/Input/TestOBJImporter.png}
)

vtk_add_test_cxx(vtkIOImportCxxTests tests
  TestOBJImporter-SharedMtl,TestOBJImporter.cxx
    DATA{../Data/Input/TestOBJImporter-SharedMtl.obj}
    DATA{../Data/Input/TestOBJImporter-SharedMtl.mtl}
)


vtk_add_test_cxx(vtkIOImportCxxTests tests
  TestOBJImporter-VtNoIndices,TestOBJImporter.cxx
    DATA{../Data/Input/TestOBJImporter-VtNoIndices.obj}
    DATA{../Data/Input/TestOBJImporter-VtNoIndices.mtl}
    DATA{../Data/Input/TestOBJImporter-VtNoIndices.png}
)

vtk_add_test_cxx(vtkIOImportCxxTests tests
  TestOBJImporter-ScalarsDuplication,TestOBJImporter.cxx
    DATA{../Data/Input/TestOBJImporter-ScalarsDuplication.obj}
)

vtk_add_test_cxx(vtkIOImportCxxTests tests   
  TestOBJImporter-GroupFirstLine,TestOBJImporter.cxx
    DATA{../Data/Input/group_first_line.obj}
)

# Test a malformed file
vtk_add_test_cxx(vtkIOImportCxxTests tests
  TestOBJImporter-Malformed,TestOBJImporter.cxx,NO_VALID
    DATA{../Data/Input/malformed.obj}
)

# Test an invalid file
vtk_add_test_cxx(vtkIOImportCxxTests tests
  TestOBJImporter-Invalid,TestOBJImporter.cxx,NO_VALID
    DATA{../Data/Input/world_invalid.obj}
)

# Test an file with an invalid input
vtk_add_test_cxx(vtkIOImportCxxTests tests
  TestGLTFImporter-Invalid,TestGLTFImporterInvalid.cxx,NO_VALID
    DATA{../Data/glTF/invalid.gltf}
    DATA{../Data/glTF/Duck0.bin}
)

# https://gitlab.kitware.com/vtk/vtk/-/work_items/19736
vtk_add_test_cxx(vtkIOImportCxxTests tests
  TestGLTFImporter-InvalidMesh,TestGLTFImporterInvalid.cxx,NO_VALID
    DATA{../Data/glTF/crash-input-75.gltf}
)

# https://gitlab.kitware.com/vtk/vtk/-/work_items/19732
vtk_add_test_cxx(vtkIOImportCxxTests tests
  TestGLTFImporter-InvalidAccessor,TestGLTFImporterInvalid.cxx,NO_VALID
    DATA{../Data/glTF/crash-input-72.gltf}
)

# https://gitlab.kitware.com/vtk/vtk/-/work_items/19733
vtk_add_test_cxx(vtkIOImportCxxTests tests
  TestGLTFImporter-InvalidWorker1,TestGLTFImporterInvalid.cxx,NO_VALID
    DATA{../Data/glTF/crash-input-100-107-126.gltf}
)

# https://gitlab.kitware.com/vtk/vtk/-/work_items/19734
vtk_add_test_cxx(vtkIOImportCxxTests tests
  TestGLTFImporter-InvalidWorker2,TestGLTFImporterInvalid.cxx,NO_VALID
    DATA{../Data/glTF/crash-input-112.gltf}
)

# https://gitlab.kitware.com/vtk/vtk/-/work_items/19735
vtk_add_test_cxx(vtkIOImportCxxTests tests
  TestGLTFImporter-InvalidString,TestGLTFImporterInvalid.cxx,NO_VALID
    DATA{../Data/glTF/crash-input-106.gltf}
)

# Test that a file with an unrecognized image type loads successfully with a warning
vtk_add_test_cxx(vtkIOImportCxxTests tests
  NO_VALID
  TestGLTFImporterUnknownImageType,TestGLTFImporterUnknownImageType.cxx
    DATA{../Data/glTF/UnknownImageType/UnknownImageType.gltf,dummy.avif}
)

# (vtk/vtk#19097) This test is skipped on wasm architecture.
if (NOT CMAKE_SYSTEM_NAME STREQUAL "Emscripten")
  set_tests_properties(VTK::IOImportCxx-TestOBJImporter-Malformed PROPERTIES PASS_REGULAR_EXPRESSION "Unexpected point indice value")
  set_tests_properties(VTK::IOImportCxx-TestOBJImporter-Malformed PROPERTIES FAIL_REGULAR_EXPRESSION "")
endif ()
  set_tests_properties(VTK::IOImportCxx-TestOBJImporter-Invalid PROPERTIES PASS_REGULAR_EXPRESSION "Error reading point with index")
  set_tests_properties(VTK::IOImportCxx-TestOBJImporter-Invalid PROPERTIES FAIL_REGULAR_EXPRESSION "")
  set_tests_properties(VTK::IOImportCxx-TestGLTFImporter-Invalid PROPERTIES PASS_REGULAR_EXPRESSION "Failed to open file")
  set_tests_properties(VTK::IOImportCxx-TestGLTFImporter-Invalid PROPERTIES FAIL_REGULAR_EXPRESSION "")
  set_tests_properties(VTK::IOImportCxx-TestGLTFImporter-InvalidMesh PROPERTIES PASS_REGULAR_EXPRESSION "Invalid node mesh index")
  set_tests_properties(VTK::IOImportCxx-TestGLTFImporter-InvalidMesh PROPERTIES FAIL_REGULAR_EXPRESSION "")
  set_tests_properties(VTK::IOImportCxx-TestGLTFImporter-InvalidAccessor PROPERTIES PASS_REGULAR_EXPRESSION "Invalid accessor index")
  set_tests_properties(VTK::IOImportCxx-TestGLTFImporter-InvalidAccessor PROPERTIES FAIL_REGULAR_EXPRESSION "")
  set_tests_properties(VTK::IOImportCxx-TestGLTFImporter-InvalidWorker1 PROPERTIES PASS_REGULAR_EXPRESSION "Error loading mesh.primitive attribute")
  set_tests_properties(VTK::IOImportCxx-TestGLTFImporter-InvalidWorker1 PROPERTIES FAIL_REGULAR_EXPRESSION "")
  set_tests_properties(VTK::IOImportCxx-TestGLTFImporter-InvalidWorker2 PROPERTIES PASS_REGULAR_EXPRESSION "Error loading mesh.primitive attribute")
  set_tests_properties(VTK::IOImportCxx-TestGLTFImporter-InvalidWorker2 PROPERTIES FAIL_REGULAR_EXPRESSION "")
  set_tests_properties(VTK::IOImportCxx-TestGLTFImporter-InvalidString PROPERTIES PASS_REGULAR_EXPRESSION "Invalid node index")
  set_tests_properties(VTK::IOImportCxx-TestGLTFImporter-InvalidString PROPERTIES FAIL_REGULAR_EXPRESSION "")

vtk_add_test_cxx(vtkIOImportCxxTests tests
  TestVRMLImporter.cxx,NO_VALID
  TestVRMLNormals.cxx
)

vtk_add_test_cxx(vtkIOImportCxxTests tests NO_SERDES
  TestVRMLNodesPlayground,TestVRMLNodes.cxx DATA{../../../../Testing/Data/Playground.wrl} 0 20 -1 0 0 -2 7.5
)

vtk_add_test_cxx(vtkIOImportCxxTests tests NO_SERDES
  TestVRMLNodesKiCAD,TestVRMLNodes.cxx DATA{../../../../Testing/Data/KiCADExport.wrl} 0.0815 -0.06 1 0.0815 -0.06 0 0.02
)

vtk_add_test_cxx(vtkIOImportCxxTests tests
  TestGLTFImporter,TestGLTFImporter.cxx DATA{../Data/glTF/Avocado/Avocado.glb} 0 -1 1 0 0 0
)

vtk_add_test_cxx(vtkIOImportCxxTests tests
  TestGLTFImporterStream,TestGLTFImporter.cxx DATA{../Data/glTF/Avocado/Avocado.glb} 1 -1 1 0 0 0
)

vtk_add_test_cxx(vtkIOImportCxxTests tests
  TestGLTFImporterTexCoord,TestGLTFImporter.cxx DATA{../Data/glTF/TexturedMonkey.glb} 0 -1 1 0 0 0
)

vtk_add_test_cxx(vtkIOImportCxxTests tests
  LOOSE_VALID
  TestGLTFImporterPBR,TestGLTFImporter.cxx DATA{../Data/glTF/WaterBottle/WaterBottle.glb} 0 -1 1 0 0 0
)

vtk_add_test_cxx(vtkIOImportCxxTests tests
  LOOSE_VALID
  TestGLTFImporterPBRStream,TestGLTFImporter.cxx DATA{../Data/glTF/WaterBottle/WaterBottle.glb} 1 -1 1 0 0 0
)

vtk_add_test_cxx(vtkIOImportCxxTests tests
  LOOSE_VALID
  TestGLTFImporterNonBinaryStream,TestGLTFImporter.cxx DATA{../Data/glTF/Cameras/Cameras.gltf} 1 1 1 0 2 0
)

vtk_add_test_cxx(vtkIOImportCxxTests tests
  TestGLTFImporterKHRLightsPunctual,TestGLTFImporter.cxx DATA{../Data/glTF/Lights/lights.gltf} 0 0 1 5 1 0
)

vtk_add_test_cxx(vtkIOImportCxxTests tests
  TestGLTFImporterCamera,TestGLTFImporter.cxx DATA{../Data/glTF/Cameras/Cameras.gltf} 0 1 1 0 2 0
)

vtk_add_test_cxx(vtkIOImportCxxTests tests
  TestGLTFImporterUnlit,TestGLTFImporter.cxx DATA{../Data/glTF/UnlitTest/UnlitTest.glb} 0 -1 2 0 0 0
)

vtk_add_test_cxx(vtkIOImportCxxTests tests
  TestGLTFImporterAnimation,TestGLTFImporter.cxx DATA{../Data/glTF/BoxAnimated/BoxAnimated.gltf,BoxAnimated0.bin} 0 -1 2 0 0 1 4 1
)

vtk_add_test_cxx(vtkIOImportCxxTests tests
  TestGLTFImporterArmature,TestGLTFImporter.cxx DATA{../Data/glTF/Armature.gltf} 0 -1 1 0 0 1 2 0.5
)

vtk_add_test_cxx(vtkIOImportCxxTests tests
  TestGLTFImporterURITexture,TestGLTFImporter.cxx DATA{../Data/glTF/Lantern/Lantern.gltf} 0 -1 3 0 0 0)

vtk_module_test_data("${CMAKE_CURRENT_SOURCE_DIR}/../Data/glTF/Lantern/Lantern.bin")
vtk_module_test_data("${CMAKE_CURRENT_SOURCE_DIR}/../Data/glTF/Lantern/Lantern_baseColor.png")
vtk_module_test_data("${CMAKE_CURRENT_SOURCE_DIR}/../Data/glTF/Lantern/Lantern_emissive.png")
vtk_module_test_data("${CMAKE_CURRENT_SOURCE_DIR}/../Data/glTF/Lantern/Lantern_normal.png")
vtk_module_test_data("${CMAKE_CURRENT_SOURCE_DIR}/../Data/glTF/Lantern/Lantern_roughnessMetallic.png")

vtk_add_test_cxx(vtkIOImportCxxTests tests
  TestGLTFImporterOpacity,TestGLTFImporter.cxx DATA{../Data/glTF/alpha.glb} 0 -1 16 0 0 0
)

vtk_add_test_cxx(vtkIOImportCxxTests tests
  TestGLTFImporterKHRTextureTransform,TestGLTFImporter.cxx DATA{../Data/glTF/TextureTransform.glb} 0 -1 1 0 0 0
)

vtk_add_test_cxx(vtkIOImportCxxTests tests
  TestGLTFImporterHierarchy,TestGLTFImporterHierarchy.cxx DATA{../Data/glTF/ABeautifulGame/ABeautifulGame.glb} DATA{../Data/SceneHierarchies/ABeautifulGame.xml}
)

vtk_add_test_cxx(vtkIOImportCxxTests tests
  TestGLTFImporterHierarchySameName,TestGLTFImporterHierarchy.cxx DATA{../Data/glTF/TwoQuadsSameName.glb} DATA{../Data/SceneHierarchies/TwoQuadsSameName.xml}
)

vtk_add_test_cxx(vtkIOImportCxxTests tests
  TestGLTFImporterTextureSamplerDefaults,TestGLTFImporter.cxx DATA{../Data/glTF/texture-sampler-defaults.gltf} 0 -1 3 0 0 0
)

vtk_add_test_cxx(vtkIOImportCxxTests tests
  TestGLTFImporterCameraMove,TestGLTFImporterCameraMove.cxx DATA{../Data/glTF/Cameras/Cameras.gltf} 0 30 20
)

vtk_add_test_cxx(vtkIOImportCxxTests tests
  TestGLTFImporterMultipleBuffers,TestGLTFImporter.cxx DATA{../Data/glTF/world.glb} 0 -1 1 0 0 0
)

vtk_add_test_cxx(vtkIOImportCxxTests tests
  TestGLTFImporterUnlitTexture,TestGLTFImporter.cxx DATA{../Data/glTF/unlit-texture.glb} 0 -1 2 0 0 0
)

vtk_add_test_cxx(vtkIOImportCxxTests tests
  TestGLTFImporterUnlitTextureSRGB,TestGLTFImporter.cxx DATA{../Data/glTF/unlit-srgb.glb} 0 -1 1 0 0 0
)

vtk_add_test_cxx(vtkIOImportCxxTests tests
  TestGLTFImporterKHRMaterialsIOR,TestGLTFImporter.cxx DATA{../Data/glTF/iorTest.glb} 0 -1 3 0 0 0
)

vtk_add_test_cxx(vtkIOImportCxxTests tests
  TestGLTFImporterPointLightIntensity,TestGLTFImporter.cxx DATA{../Data/glTF/PointLightIntensityTest.glb} 0 -1 13 8 0 0
)

# CC-BY 4.0
# 2021, Analytical Graphics, Inc.
# https://github.com/KhronosGroup/glTF-Sample-Assets/tree/main/Models/SpecularTest
vtk_add_test_cxx(vtkIOImportCxxTests tests
  TestGLTFImporterKHRMaterialsSpecular,TestGLTFImporter.cxx DATA{../Data/glTF/SpecularTest.glb} 0 -1 24 0 0 0 0 0 DATA{../../../../Testing/Data/spiaggia_di_mondello_1k.hdr}
)

vtk_add_test_cxx(vtkIOImportCxxTests tests
  TestGLTFImporterKHRGaussianSplatting,TestGLTFImporter.cxx DATA{../Data/glTF/gaussian_splatting.glb} 0 -1 1 0 0 0
)

vtk_add_test_cxx(vtkIOImportCxxTests tests
  TestGLTFImporterUnlitWithOpacity,TestGLTFImporter.cxx DATA{../Data/glTF/cube_opacity_map_unlit.glb} 0 -1 1 0 0 0
)

vtk_add_test_cxx(vtkIOImportCxxTests tests
  NO_VALID
  TestImportGLFTExportOBJ,TestImportExportOBJ.cxx
  DATA{../Data/glTF/Avocado/Avocado.glb}
  ${TEMP}/Avocado
)

vtk_add_test_cxx(vtkIOImportCxxTests tests
  NO_VALID
  TestImport3DSExportOBJ,TestImportExportOBJ.cxx
  DATA{../../../../Testing/Data/iflamigm.3ds}
  ${TEMP}/iflamigm
)

vtk_add_test_cxx(vtkIOImportCxxTests tests
  NO_SERDES
  TestImport3DS,TestImportOBJ.cxx
  ${TEMP}/iflamigm.obj
  ${TEMP}/iflamigm.mtl
  ${TEMP}
)

set_tests_properties(VTK::IOImportCxx-TestImport3DS
      PROPERTIES
      DEPENDS
      "VTK::IOImportCxx-TestImport3DSExportOBJ"
)

vtk_add_test_cxx(vtkIOImportCxxTests tests
  NO_SERDES
  TestImportGLFT,TestImportOBJ.cxx
  ${TEMP}/Avocado.obj
  ${TEMP}/Avocado.mtl
  ${TEMP}
)

set_tests_properties(VTK::IOImportCxx-TestImportGLFT
      PROPERTIES
      DEPENDS
      "VTK::IOImportCxx-TestImportGLFTExportOBJ"
)

vtk_add_test_cxx(vtkIOImportCxxTests tests
  TestGLTFImporterGaussianSphericalHarmonics.cxx
  DATA{../../../../Testing/Data/GaussianSplatting/hornedlizard_small_d3.glb}
)

vtk_test_cxx_executable(vtkIOImportCxxTests tests
  DISABLE_FLOATING_POINT_EXCEPTIONS
  RENDERING_FACTORY)
