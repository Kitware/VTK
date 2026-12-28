// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
// A shaded volume lit by a light of the scene looks the same whatever the shape of the box its
// voxels fill. The same cylinder is drawn in a cube and in a box that only just holds it, with
// the same spacing, camera and light. The normals of the two have to agree: a gradient that is
// turned into a normal by the matrix that places the texture is tilted towards the longest side
// of a volume that is not a cube.

#include "vtkCamera.h"
#include "vtkColorTransferFunction.h"
#include "vtkGPUVolumeRayCastMapper.h"
#include "vtkImageData.h"
#include "vtkLight.h"
#include "vtkNew.h"
#include "vtkPiecewiseFunction.h"
#include "vtkPointData.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkSmartPointer.h"
#include "vtkUnsignedCharArray.h"
#include "vtkVolume.h"
#include "vtkVolumeProperty.h"
#include "vtkWindowToImageFilter.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <vector>

namespace
{
/// A cylinder of radius 8 along z, through the middle of a volume of the given size.
vtkSmartPointer<vtkImageData> Cylinder(int nx, int ny, int nz)
{
  vtkSmartPointer<vtkImageData> image = vtkSmartPointer<vtkImageData>::New();
  image->SetDimensions(nx, ny, nz);
  image->SetOrigin(-0.5 * (nx - 1), -0.5 * (ny - 1), -0.5 * (nz - 1));
  image->AllocateScalars(VTK_UNSIGNED_CHAR, 1);
  auto* scalars = vtkUnsignedCharArray::SafeDownCast(image->GetPointData()->GetScalars());
  vtkIdType index = 0;
  for (int z = 0; z < nz; ++z)
  {
    for (int y = 0; y < ny; ++y)
    {
      for (int x = 0; x < nx; ++x, ++index)
      {
        const double radius = std::hypot(x - 0.5 * (nx - 1), y - 0.5 * (ny - 1));
        scalars->SetValue(index,
          static_cast<unsigned char>(255.0 * std::clamp((8.0 - radius) / 3.0 + 0.5, 0.0, 1.0)));
      }
    }
  }
  return image;
}

std::vector<unsigned char> Draw(vtkRenderWindow* window)
{
  window->Render();
  vtkNew<vtkWindowToImageFilter> grab;
  grab->SetInput(window);
  grab->SetInputBufferTypeToRGB();
  grab->ReadFrontBufferOff();
  grab->Update();
  auto* pixels =
    vtkUnsignedCharArray::SafeDownCast(grab->GetOutput()->GetPointData()->GetScalars());
  return { pixels->GetPointer(0), pixels->GetPointer(0) + pixels->GetNumberOfValues() };
}
}

int TestGPURayCastVolumeLightBoxShape(int, char*[])
{
  vtkNew<vtkGPUVolumeRayCastMapper> mapper;
  // Jitter would move the samples between the two frames.
  mapper->UseJitteringOff();
  mapper->AutoAdjustSampleDistancesOff();
  mapper->SetSampleDistance(0.5);

  vtkNew<vtkColorTransferFunction> color;
  color->AddRGBPoint(0.0, 0.9, 0.7, 0.3);
  color->AddRGBPoint(255.0, 0.9, 0.7, 0.3);
  vtkNew<vtkPiecewiseFunction> opacity;
  opacity->AddPoint(0.0, 0.0);
  opacity->AddPoint(100.0, 0.0);
  opacity->AddPoint(150.0, 1.0);
  opacity->AddPoint(255.0, 1.0);
  vtkNew<vtkVolumeProperty> property;
  property->SetColor(color);
  property->SetScalarOpacity(opacity);
  property->SetScalarOpacityUnitDistance(1.0);
  property->SetInterpolationTypeToLinear();
  property->ShadeOn();
  property->SetAmbient(0.1);
  property->SetDiffuse(0.9);
  property->SetSpecular(0.0);

  vtkNew<vtkVolume> volume;
  volume->SetMapper(mapper);
  volume->SetProperty(property);

  vtkNew<vtkRenderer> renderer;
  renderer->SetBackground(0.0, 0.0, 0.0);
  renderer->AddVolume(volume);
  // A light of the scene, off to one side, in place of the headlight.
  renderer->AutomaticLightCreationOff();
  vtkNew<vtkLight> light;
  light->SetLightTypeToSceneLight();
  light->SetPositional(false);
  light->SetFocalPoint(0.0, 0.0, 0.0);
  light->SetPosition(-200.0, 150.0, 120.0);
  renderer->AddLight(light);

  vtkNew<vtkRenderWindow> window;
  window->SetSize(300, 300);
  window->SetMultiSamples(0);
  window->AddRenderer(renderer);

  vtkCamera* camera = renderer->GetActiveCamera();
  camera->SetFocalPoint(0.0, 0.0, 0.0);
  camera->SetPosition(160.0, 120.0, 60.0);
  camera->SetViewUp(0.0, 0.0, 1.0);
  camera->SetViewAngle(30.0);
  camera->SetClippingRange(50.0, 500.0);

  mapper->SetInputData(Cylinder(101, 101, 101));
  const std::vector<unsigned char> cube = Draw(window);
  mapper->SetInputData(Cylinder(21, 31, 101));
  const std::vector<unsigned char> thin = Draw(window);

  if (cube.size() != thin.size() || cube.empty())
  {
    std::cerr << "The two frames could not be read back.\n";
    return EXIT_FAILURE;
  }
  std::size_t lit = 0;
  double total = 0.0;
  for (std::size_t i = 0; i + 2 < cube.size(); i += 3)
  {
    if (cube[i] + cube[i + 1] + cube[i + 2] > 30)
    {
      ++lit;
      for (int c = 0; c < 3; ++c)
      {
        total += std::abs(static_cast<int>(cube[i + c]) - static_cast<int>(thin[i + c]));
      }
    }
  }
  if (lit < 3000)
  {
    std::cerr << "Only " << lit << " pixels of the cylinder were drawn.\n";
    return EXIT_FAILURE;
  }
  const double mean = total / (3.0 * lit);
  std::cout << "The cylinder differs by " << mean << " levels between the two volumes, over " << lit
            << " pixels.\n";
  if (mean > 2.0)
  {
    std::cerr << "The shape of the volume changed how the cylinder is lit.\n";
    return EXIT_FAILURE;
  }
  return EXIT_SUCCESS;
}
