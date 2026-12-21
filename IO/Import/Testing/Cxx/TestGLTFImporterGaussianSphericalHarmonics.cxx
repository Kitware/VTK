// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#include "vtkActor.h"
#include "vtkActorCollection.h"
#include "vtkCamera.h"
#include "vtkGLTFImporter.h"
#include "vtkImageData.h"
#include "vtkInteractorStyleTrackballCamera.h"
#include "vtkNew.h"
#include "vtkOpenGLPointGaussianMapper.h"
#include "vtkPointData.h"
#include "vtkPolyData.h"
#include "vtkRegressionTestImage.h"
#include "vtkRenderWindow.h"
#include "vtkRenderWindowInteractor.h"
#include "vtkRenderer.h"
#include "vtkStringFormatter.h"
#include "vtkUnsignedCharArray.h"
#include "vtkWindowToImageFilter.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>

#define CHECK(condition)                                                                           \
  do                                                                                               \
  {                                                                                                \
    if (!(condition))                                                                              \
    {                                                                                              \
      std::cerr << "Line " << __LINE__ << ": check failed: " #condition << std::endl;              \
      return EXIT_FAILURE;                                                                         \
    }                                                                                              \
  } while (false)

// Import the degree-three horned-lizard SPZ converted to an uncompressed GLB.
// Check that every glTF SH coefficient reaches the mapper in its grouped layout,
// that each higher degree changes the rendered colors, and compare the full scene.
int TestGLTFImporterGaussianSphericalHarmonics(int argc, char* argv[])
{
  CHECK(argc > 1);
  vtkNew<vtkRenderer> renderer;
  renderer->UseOITOff();
  renderer->SetBackground(0.2, 0.2, 0.2);
  vtkNew<vtkRenderWindow> window;
  window->AddRenderer(renderer);
  window->SetSize(300, 300);
  window->SetMultiSamples(0);
  vtkNew<vtkGLTFImporter> importer;
  importer->SetFileName(argv[1]);
  importer->SetRenderWindow(window);
  CHECK(importer->Update());
  CHECK(importer->GetImportedActors()->GetNumberOfItems() == 1);
  auto* actor = importer->GetImportedActors()->GetLastActor();
  auto* mapper = vtkOpenGLPointGaussianMapper::SafeDownCast(actor->GetMapper());
  CHECK(mapper);
  auto* data = mapper->GetInput();
  CHECK(data && data->GetNumberOfPoints() == 13296);
  const char* names[] = { "sh_degree_1", "sh_degree_2", "sh_degree_3" };
  CHECK(mapper->GetSHDegree1Array() && std::strcmp(mapper->GetSHDegree1Array(), names[0]) == 0);
  CHECK(mapper->GetSHDegree2Array() && std::strcmp(mapper->GetSHDegree2Array(), names[1]) == 0);
  CHECK(mapper->GetSHDegree3Array() && std::strcmp(mapper->GetSHDegree3Array(), names[2]) == 0);
  for (int degree = 1; degree <= 3; ++degree)
  {
    auto* encoded =
      vtkUnsignedCharArray::SafeDownCast(data->GetPointData()->GetArray(names[degree - 1]));
    CHECK(encoded && encoded->GetNumberOfComponents() == 3 * (2 * degree + 1));
    CHECK(encoded->GetNumberOfTuples() == data->GetNumberOfPoints());
    for (int coefficient = 0; coefficient < 2 * degree + 1; ++coefficient)
    {
      const std::string name = "KHR_gaussian_splatting:SH_DEGREE_" + vtk::to_string(degree) +
        "_COEF_" + vtk::to_string(coefficient);
      auto* source = data->GetPointData()->GetArray(name.c_str());
      CHECK(source && source->GetNumberOfComponents() == 3);
      CHECK(source->GetNumberOfTuples() == data->GetNumberOfPoints());
      for (vtkIdType point = 0; point < data->GetNumberOfPoints(); ++point)
      {
        for (int channel = 0; channel < 3; ++channel)
        {
          const double value = source->GetComponent(point, channel);
          CHECK(encoded->GetTypedComponent(point, 3 * coefficient + channel) ==
            static_cast<unsigned char>(127.5 * (std::clamp(value, -1.0, 1.0) + 1.0)));
        }
      }
    }
  }

  // CPU-sorted instancing also supports WebGL, which has no geometry shaders.
  mapper->UseInstancingOn();
  mapper->UseDepthSortingOn();
  constexpr double variance = 0.3 * 4.0 / (300 * 300);
  mapper->SetLowpassMatrix(variance, 0.0, variance);
  auto* camera = renderer->GetActiveCamera();
  camera->SetPosition(3.6, -0.5, 4.2);
  camera->SetFocalPoint(data->GetCenter());
  camera->SetViewUp(0, -1, 0);
  renderer->ResetCameraClippingRange();

  // Compare each degree with the preceding degrees at the same camera position.
  // This detects coefficients that were loaded but never selected for rendering.
  mapper->SetSHDegree1Array(nullptr);
  mapper->SetSHDegree2Array(nullptr);
  mapper->SetSHDegree3Array(nullptr);
  vtkNew<vtkImageData> previous;
  vtkNew<vtkWindowToImageFilter> capture;
  capture->SetInput(window);
  capture->ReadFrontBufferOff();
  capture->ShouldRerenderOff();
  for (int degree = 0; degree <= 3; ++degree)
  {
    switch (degree)
    {
      case 1:
        mapper->SetSHDegree1Array(names[0]);
        break;
      case 2:
        mapper->SetSHDegree2Array(names[1]);
        break;
      case 3:
        mapper->SetSHDegree3Array(names[2]);
        break;
    }
    window->Render();
    capture->Modified();
    capture->Update();
    if (degree > 0)
    {
      auto* before = vtkUnsignedCharArray::SafeDownCast(previous->GetPointData()->GetScalars());
      auto* after =
        vtkUnsignedCharArray::SafeDownCast(capture->GetOutput()->GetPointData()->GetScalars());
      CHECK(before && after && before->GetNumberOfValues() == after->GetNumberOfValues());
      vtkIdType changed = 0;
      for (vtkIdType value = 0; value < after->GetNumberOfValues(); ++value)
      {
        changed += std::abs(int(before->GetValue(value)) - int(after->GetValue(value))) > 1;
      }
      CHECK(changed > 100);
    }
    previous->DeepCopy(capture->GetOutput());
  }

  vtkNew<vtkRenderWindowInteractor> interactor;
  vtkNew<vtkInteractorStyleTrackballCamera> style;
  interactor->SetInteractorStyle(style);
  interactor->SetRenderWindow(window);
  const int result = vtkRegressionTestImage(window);
  if (result == vtkRegressionTester::DO_INTERACTOR)
  {
    interactor->Start();
  }
  return !result;
}
