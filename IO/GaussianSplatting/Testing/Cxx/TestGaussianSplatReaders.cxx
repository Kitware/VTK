// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#include "vtkActor.h"
#include "vtkCamera.h"
#include "vtkInteractorStyleTrackballCamera.h"
#include "vtkNew.h"
#include "vtkOpenGLPointGaussianMapper.h"
#include "vtkPointGaussianMapper.h"
#include "vtkPolyData.h"
#include "vtkProperty.h"
#include "vtkRegressionTestImage.h"
#include "vtkRenderWindow.h"
#include "vtkRenderWindowInteractor.h"
#include "vtkRenderer.h"
#include "vtkSPZReader.h"
#include "vtkShader.h"
#include "vtkSmartPointer.h"
#include "vtkSplatReader.h"
#include "vtkTestUtilities.h"
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>

// Adapt F3D's SPLAT, SPZ degree 0-3, and SPZ version-3 rendering cases to
// vtkPointGaussianMapper. UseKnownArrays selects the readers' decoded scale,
// rotation, and RGBA arrays automatically. CPU-sorted instancing also exercises WebGL2.
// The --gpu-sorting variants use geometry shaders and compute sorting, comparing
// against the same baselines. Skip those variants if compute shaders are unavailable.
int TestGaussianSplatReaders(int argc, char* argv[])
{
  const char* file = nullptr;
  bool gpuSorting = false;
  for (int i = 1; i < argc; ++i)
  {
    if (std::strcmp(argv[i], "--file") == 0 && i + 1 < argc)
    {
      file = argv[i + 1];
    }
    gpuSorting |= std::strcmp(argv[i], "--gpu-sorting") == 0;
  }
  if (!file)
  {
    return EXIT_FAILURE;
  }
  const std::string relative = std::string("Data/GaussianSplatting/") + file;
  char* name = vtkTestUtilities::ExpandDataFileName(argc, argv, relative.c_str());
  const bool splat = std::string(file).find(".splat") != std::string::npos;
  vtkSmartPointer<vtkAbstractPolyDataReader> reader;
  if (splat)
  {
    reader = vtkSmartPointer<vtkSplatReader>::New();
  }
  else
  {
    reader = vtkSmartPointer<vtkSPZReader>::New();
  }
  reader->SetFileName(name);
  delete[] name;
  reader->Update();
  if (!reader->GetOutput()->GetNumberOfPoints())
  {
    return EXIT_FAILURE;
  }
  vtkNew<vtkPointGaussianMapper> mapper;
  mapper->SetInputConnection(reader->GetOutputPort());
  mapper->EmissiveOff();
  auto* glMapper = vtkOpenGLPointGaussianMapper::SafeDownCast(mapper);
  glMapper->UseKnownArraysOn();
  glMapper->SetUseInstancing(!gpuSorting);
  glMapper->UseDepthSortingOn();
  constexpr int size = 300;
  const double variance = 0.3 * 4.0 / (size * size);
  mapper->SetLowpassMatrix(variance, 0.0, variance);
  vtkNew<vtkActor> actor;
  actor->SetMapper(mapper);
  actor->ForceTranslucentOn();
  actor->GetProperty()->LightingOff();
  vtkNew<vtkRenderer> renderer;
  renderer->UseOITOff();
  renderer->SetBackground(0.2, 0.2, 0.2);
  renderer->AddActor(actor);
  auto* camera = renderer->GetActiveCamera();
  const bool bonsai = std::string(file) == "bonsai.spz";
  double cameraZ = 4.2;
  if (splat)
  {
    cameraZ = -4.2;
  }
  else if (bonsai)
  {
    cameraZ = -3.2;
  }
  camera->SetPosition(bonsai ? -2.6 : -3.6, 0.5, cameraZ);
  camera->SetFocalPoint(reader->GetOutput()->GetCenter());
  camera->SetViewUp(0.0, splat || bonsai ? -1.0 : 1.0, 0.0);
  renderer->ResetCameraClippingRange();
  vtkNew<vtkRenderWindow> window;
  window->SetSize(size, size);
  window->SetMultiSamples(0);
  window->AddRenderer(renderer);
  vtkNew<vtkRenderWindowInteractor> interactor;
  vtkNew<vtkInteractorStyleTrackballCamera> style;
  interactor->SetInteractorStyle(style);
  interactor->SetRenderWindow(window);
  window->Render();
  if (gpuSorting)
  {
    // Query after rendering has created the OpenGL context. A CPU fallback
    // must not count as coverage of the GPU-sorting test cases.
    if (!vtkShader::IsComputeShaderSupported())
    {
      std::cout << "Skipping GPU sorting: compute shaders are unavailable.\n";
      return 125;
    }
    std::cout << "GPU sorting: compute shaders available, instancing disabled.\n";
  }
  const int result = vtkRegressionTestImage(window);
  if (result == vtkRegressionTester::DO_INTERACTOR)
  {
    interactor->Start();
  }
  return !result;
}
