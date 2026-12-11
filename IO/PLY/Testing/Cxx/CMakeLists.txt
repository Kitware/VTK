vtk_add_test_cxx(vtkIOPLYCxxTests tests
  TestPLYReader.cxx
  TestPLYReaderCustomProperties.cxx,NO_VALID,NO_OUTPUT
  TestPLYReaderIntensity.cxx
  TestPLYReaderInvalidFaceIndex.cxx,NO_VALID,NO_OUTPUT
  TestPLYReaderPointCloud.cxx
  TestPLYWriterAlpha.cxx
  TestPLYWriter.cxx,NO_VALID
  TestPLYWriterString.cxx,NO_VALID,NO_OUTPUT
  TestPLYWriterNormals.cxx,NO_VALID
  )
vtk_add_test_cxx(vtkIOPLYCxxTests tests
  TestPLYReaderTextureUVPoints,TestPLYReaderTextureUV.cxx squareTextured.ply
  vtk.png
)
vtk_add_test_cxx(vtkIOPLYCxxTests tests
  TestPLYReaderTextureUVPointsWithST,TestPLYReaderTextureUV.cxx squareTexturedWithST.ply
  vtk.png
)
vtk_add_test_cxx(vtkIOPLYCxxTests tests
  TestPLYReaderTextureUVFaces,TestPLYReaderTextureUV.cxx squareTexturedFaces.ply
  two_vtk_logos_stacked.png
)
vtk_add_test_cxx(vtkIOPLYCxxTests tests
  TestPLYReaderFaceTexturedWithReusedTCoord,TestPLYReaderTextureUV.cxx FaceTexturedWithReusedTCoords.ply
  vtk.png
)
vtk_test_cxx_executable(vtkIOPLYCxxTests tests)
