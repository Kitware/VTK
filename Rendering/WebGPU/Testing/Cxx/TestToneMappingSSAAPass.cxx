// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

// vtkSSAAPass under vtkToneMappingPass has to draw into the color texture of the tone mapping
// pass, and keep colors above 1 for the operator. This renders a sphere lit brightly enough to
// exceed 1 with vtkToneMappingPass delegating to vtkRenderStepsPass, and to vtkSSAAPass
// delegating to vtkRenderStepsPass, and compares the images.

#include "vtkActor.h"
#include "vtkImageData.h"
#include "vtkLight.h"
#include "vtkLogger.h"
#include "vtkNew.h"
#include "vtkPointData.h"
#include "vtkPolyDataMapper.h"
#include "vtkProperty.h"
#include "vtkRenderStepsPass.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkSSAAPass.h"
#include "vtkSphereSource.h"
#include "vtkToneMappingPass.h"
#include "vtkUnsignedCharArray.h"
#include "vtkWindowToImageFilter.h"

#include <cstdlib>
#include <vector>

namespace
{
constexpr int WindowSize = 200;

std::vector<unsigned char> Render(bool toneMap, bool supersample)
{
  vtkNew<vtkRenderer> renderer;
  renderer->SetBackground(0.1, 0.1, 0.1);
  renderer->AutomaticLightCreationOff();
  vtkNew<vtkLight> light;
  light->SetLightTypeToHeadlight();
  light->SetIntensity(4.0);
  renderer->AddLight(light);

  vtkNew<vtkSphereSource> sphere;
  sphere->SetThetaResolution(64);
  sphere->SetPhiResolution(64);
  vtkNew<vtkPolyDataMapper> mapper;
  mapper->SetInputConnection(sphere->GetOutputPort());
  vtkNew<vtkActor> actor;
  actor->SetMapper(mapper);
  actor->GetProperty()->SetColor(0.8, 0.6, 0.4);
  renderer->AddActor(actor);

  vtkNew<vtkRenderWindow> window;
  window->SetMultiSamples(0);
  window->SetSize(WindowSize, WindowSize);
  window->AddRenderer(renderer);
  renderer->ResetCamera();

  vtkNew<vtkRenderStepsPass> renderSteps;
  vtkNew<vtkSSAAPass> ssaa;
  ssaa->SetDelegatePass(renderSteps);
  vtkNew<vtkToneMappingPass> toneMapping;
  toneMapping->SetToneMappingType(vtkToneMappingPass::Reinhard);
  if (supersample)
  {
    toneMapping->SetDelegatePass(ssaa);
  }
  else
  {
    toneMapping->SetDelegatePass(renderSteps);
  }
  if (toneMap)
  {
    renderer->SetPass(toneMapping);
  }
  else
  {
    renderer->SetPass(renderSteps);
  }

  // Twice, so that resources reused from the first frame are covered as well.
  window->Render();
  window->Render();

  vtkNew<vtkWindowToImageFilter> capture;
  capture->SetInput(window);
  capture->Update();
  auto* scalars =
    vtkUnsignedCharArray::SafeDownCast(capture->GetOutput()->GetPointData()->GetScalars());
  if (scalars == nullptr || scalars->GetNumberOfComponents() != 3)
  {
    vtkLog(ERROR, "no pixels captured");
    return {};
  }
  const auto* begin = scalars->GetPointer(0);
  return std::vector<unsigned char>(begin, begin + scalars->GetNumberOfValues());
}

// Number of pixels with a channel that differs by more than `tolerance`.
std::size_t CountDifferentPixels(
  const std::vector<unsigned char>& a, const std::vector<unsigned char>& b, int tolerance)
{
  std::size_t count = 0;
  for (std::size_t i = 0; i + 2 < a.size(); i += 3)
  {
    for (std::size_t c = 0; c < 3; ++c)
    {
      if (std::abs(static_cast<int>(a[i + c]) - static_cast<int>(b[i + c])) > tolerance)
      {
        ++count;
        break;
      }
    }
  }
  return count;
}
}

int TestToneMappingSSAAPass(int, char*[])
{
  const std::size_t pixelCount = static_cast<std::size_t>(WindowSize) * WindowSize;
  const std::vector<unsigned char> untoned = Render(false, false);
  const std::vector<unsigned char> reference = Render(true, false);
  const std::vector<unsigned char> image = Render(true, true);
  if (untoned.size() != 3 * pixelCount || reference.size() != 3 * pixelCount ||
    image.size() != 3 * pixelCount)
  {
    vtkLog(ERROR, "could not capture the renders");
    return EXIT_FAILURE;
  }
  // Tone mapping has to change a good part of the image, or the comparison below proves nothing.
  const std::size_t tonedPixels = CountDifferentPixels(untoned, reference, 16);
  if (tonedPixels * 10 < pixelCount)
  {
    vtkLog(ERROR, "tone mapping changes only " << tonedPixels << " of " << pixelCount << " pixels");
    return EXIT_FAILURE;
  }
  // Supersampling changes the pixels on the silhouette of the sphere.
  const std::size_t allowed = tonedPixels / 20;
  const std::size_t different = CountDifferentPixels(reference, image, 16);
  if (different > allowed)
  {
    vtkLog(ERROR,
      "" << different << " of " << pixelCount << " pixels differ with vtkSSAAPass under "
         << "vtkToneMappingPass (allowed " << allowed << ", tone mapping changes " << tonedPixels
         << ")");
    return EXIT_FAILURE;
  }
  vtkLog(INFO,
    "vtkSSAAPass under vtkToneMappingPass matches, " << different << " of " << pixelCount
                                                     << " pixels differ");
  return EXIT_SUCCESS;
}
