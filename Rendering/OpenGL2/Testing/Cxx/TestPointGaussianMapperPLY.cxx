// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "vtkActor.h"
#include "vtkCamera.h"
#include "vtkDataArray.h"
#include "vtkInteractorStyleTrackballCamera.h"
#include "vtkNew.h"
#include "vtkOpenGLPointGaussianMapper.h"
#include "vtkPLYReader.h"
#include "vtkPointData.h"
#include "vtkPointGaussianMapper.h"
#include "vtkPolyData.h"
#include "vtkProperty.h"
#include "vtkRegressionTestImage.h"
#include "vtkRenderWindow.h"
#include "vtkRenderWindowInteractor.h"
#include "vtkRenderer.h"
#include "vtkTestUtilities.h"

#include <cstdlib>
#include <cstring>
#include <iostream>

// Test reading grouped Gaussian splatting parameters from PLY and rendering them
// with vtkPointGaussianMapper. Validate the point count and required array shapes,
// then let the mapper decode scales, opacity, and spherical harmonic colors
// with UseKnownArrays enabled before comparing the rendered image. Separate CTest
// cases check the default path and SH colors with depth sorting in both rendering
// paths. Sorted instancing shares the geometry-shader SH/depth-sorting baseline.
int TestPointGaussianMapperPLY(int argc, char* argv[])
{
  bool useInstancing = false;
  bool useDepthSorting = false;
  bool useSphericalHarmonics = false;
  for (int i = 1; i < argc; ++i)
  {
    useInstancing |= std::strcmp(argv[i], "--instancing") == 0;
    useDepthSorting |= std::strcmp(argv[i], "--depth-sorting") == 0;
    useSphericalHarmonics |= std::strcmp(argv[i], "--sh") == 0;
  }
  const char* fileName =
    vtkTestUtilities::ExpandDataFileName(argc, argv, "Data/GaussianSplatting/bonsai_small.ply");
  vtkNew<vtkPLYReader> reader;
  reader->SetFileName(fileName);
  delete[] fileName;
  reader->Update();

  vtkPolyData* points = reader->GetOutput();
  vtkPointData* pointData = points->GetPointData();
  vtkDataArray* scales = pointData->GetArray("scale");
  vtkDataArray* rotations = pointData->GetArray("rot");
  vtkDataArray* opacities = pointData->GetArray("opacity");
  vtkDataArray* dc = pointData->GetArray("f_dc");
  const vtkIdType numberOfPoints = points->GetNumberOfPoints();
  if (numberOfPoints != 2655 || !scales || scales->GetNumberOfComponents() != 3 || !rotations ||
    rotations->GetNumberOfComponents() != 4 || !opacities ||
    opacities->GetNumberOfComponents() != 1 || !dc || dc->GetNumberOfComponents() != 3)
  {
    std::cerr << "The PLY reader did not load the expected Gaussian splatting parameters.\n";
    return EXIT_FAILURE;
  }

  // Keep the reader output intact. The degree-zero cases omit the optional
  // higher-order coefficients from their input copy to test base colors alone.
  vtkNew<vtkPolyData> input;
  input->ShallowCopy(points);
  if (!useSphericalHarmonics)
  {
    input->GetPointData()->RemoveArray("f_rest");
  }

  vtkNew<vtkPointGaussianMapper> mapper;
  mapper->SetInputData(input);
  mapper->EmissiveOff();
  auto* openGLMapper = vtkOpenGLPointGaussianMapper::SafeDownCast(mapper);
  openGLMapper->UseKnownArraysOn();
  openGLMapper->SetUseInstancing(useInstancing);
  openGLMapper->SetUseDepthSorting(useDepthSorting);
  constexpr int windowSize = 300;
  // Add a filtering variance of 0.3 pixels squared in both screen directions.
  // NDC spans [-1, 1], so one pixel spans 2/windowSize. Convert the variance
  // to NDC units by multiplying by (2/windowSize)^2.
  constexpr double filterVariance = 0.3 * 4.0 / (windowSize * windowSize);
  mapper->SetLowpassMatrix(filterVariance, 0.0, filterVariance);

  vtkNew<vtkActor> actor;
  actor->SetMapper(mapper);
  actor->GetProperty()->LightingOff();

  vtkNew<vtkRenderer> renderer;
  if (useDepthSorting)
  {
    // Weighted order-independent transparency ignores draw order. Use standard
    // alpha blending so this image checks the effect of back-to-front sorting.
    renderer->UseOITOff();
  }
  renderer->SetBackground(0.2, 0.2, 0.2);
  renderer->AddActor(actor);
  vtkCamera* camera = renderer->GetActiveCamera();
  camera->SetPosition(-2.6, 0.5, -3.2);
  camera->SetFocalPoint(points->GetCenter());
  camera->SetViewUp(0.0, -1.0, 0.0);
  renderer->ResetCameraClippingRange();

  vtkNew<vtkRenderWindow> window;
  window->SetSize(windowSize, windowSize);
  window->SetMultiSamples(0);
  window->AddRenderer(renderer);
  vtkNew<vtkRenderWindowInteractor> interactor;
  interactor->SetRenderWindow(window);
  vtkNew<vtkInteractorStyleTrackballCamera> style;
  interactor->SetInteractorStyle(style);
  window->Render();

  const int result = vtkRegressionTestImage(window);
  if (result == vtkRegressionTester::DO_INTERACTOR)
  {
    interactor->Start();
  }
  return !result;
}
