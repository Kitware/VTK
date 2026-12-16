// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

// Translucent geometry collected in the deep framebuffer has to be composited when the renderer
// draws through render passes too. This renders a translucent sphere in front of an opaque box
// without a render pass, with vtkRenderStepsPass, and with vtkSSAAPass, and compares the images.

#include "vtkActor.h"
#include "vtkCubeSource.h"
#include "vtkImageData.h"
#include "vtkLogger.h"
#include "vtkNew.h"
#include "vtkPointData.h"
#include "vtkPolyDataMapper.h"
#include "vtkProperty.h"
#include "vtkRenderStepsPass.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkSSAAPass.h"
#include "vtkSmartPointer.h"
#include "vtkSphereSource.h"
#include "vtkUnsignedCharArray.h"
#include "vtkWebGPURenderer.h"
#include "vtkWindowToImageFilter.h"

#include <cstdlib>
#include <vector>

namespace
{
constexpr int WindowSize = 200;

enum class PassType
{
  None,
  RenderSteps,
  SSAA
};

std::vector<unsigned char> Render(PassType passType, bool withSphere)
{
  vtkNew<vtkRenderer> renderer;
  auto* wgpuRenderer = vtkWebGPURenderer::SafeDownCast(renderer);
  if (wgpuRenderer == nullptr)
  {
    vtkLog(ERROR, "renderer is not a vtkWebGPURenderer");
    return {};
  }
  wgpuRenderer->UseDeepFramebufferTransparencyOn();
  renderer->SetBackground(0.1, 0.1, 0.1);

  vtkNew<vtkCubeSource> box;
  box->SetCenter(0.0, 0.0, -1.0);
  box->SetXLength(3.0);
  box->SetYLength(3.0);
  box->SetZLength(0.2);
  vtkNew<vtkPolyDataMapper> boxMapper;
  boxMapper->SetInputConnection(box->GetOutputPort());
  vtkNew<vtkActor> boxActor;
  boxActor->SetMapper(boxMapper);
  boxActor->GetProperty()->SetColor(0.2, 0.2, 0.8);
  boxActor->GetProperty()->LightingOff();
  renderer->AddActor(boxActor);

  vtkNew<vtkRenderWindow> window;
  window->SetMultiSamples(0);
  window->SetSize(WindowSize, WindowSize);
  window->AddRenderer(renderer);
  renderer->ResetCamera();

  if (withSphere)
  {
    // In front of the box, and small enough to leave part of the box uncovered.
    vtkNew<vtkSphereSource> sphere;
    sphere->SetCenter(0.0, 0.0, 1.0);
    sphere->SetRadius(1.0);
    sphere->SetThetaResolution(32);
    sphere->SetPhiResolution(32);
    vtkNew<vtkPolyDataMapper> sphereMapper;
    sphereMapper->SetInputConnection(sphere->GetOutputPort());
    vtkNew<vtkActor> sphereActor;
    sphereActor->SetMapper(sphereMapper);
    sphereActor->GetProperty()->SetColor(1.0, 0.0, 0.0);
    sphereActor->GetProperty()->SetOpacity(0.5);
    sphereActor->GetProperty()->LightingOff();
    renderer->AddActor(sphereActor);
  }
  renderer->ResetCameraClippingRange();

  vtkNew<vtkRenderStepsPass> renderSteps;
  vtkNew<vtkSSAAPass> ssaa;
  ssaa->SetDelegatePass(renderSteps);
  switch (passType)
  {
    case PassType::RenderSteps:
      renderer->SetPass(renderSteps);
      break;
    case PassType::SSAA:
      renderer->SetPass(ssaa);
      break;
    case PassType::None:
    default:
      break;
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

int TestDeepFramebufferRenderPasses(int, char*[])
{
  const std::size_t pixelCount = static_cast<std::size_t>(WindowSize) * WindowSize;
  const std::vector<unsigned char> boxOnly = Render(PassType::None, false);
  const std::vector<unsigned char> reference = Render(PassType::None, true);
  if (boxOnly.size() != 3 * pixelCount || reference.size() != 3 * pixelCount)
  {
    vtkLog(ERROR, "could not capture the reference renders");
    return EXIT_FAILURE;
  }
  // The sphere has to change a good part of the image, or the comparisons below prove nothing.
  const std::size_t spherePixels = CountDifferentPixels(boxOnly, reference, 32);
  if (spherePixels * 10 < pixelCount)
  {
    vtkLog(ERROR,
      "the translucent sphere changes only " << spherePixels << " of " << pixelCount << " pixels");
    return EXIT_FAILURE;
  }

  int status = EXIT_SUCCESS;
  // Supersampling changes the pixels on the silhouettes of the sphere and the box.
  const struct
  {
    PassType Type;
    const char* Name;
    std::size_t AllowedPixels;
  } cases[] = { { PassType::RenderSteps, "vtkRenderStepsPass", 0 },
    { PassType::SSAA, "vtkSSAAPass", spherePixels / 10 } };
  for (const auto& testCase : cases)
  {
    const std::vector<unsigned char> image = Render(testCase.Type, true);
    if (image.size() != reference.size())
    {
      vtkLog(ERROR, "could not capture the render with " << testCase.Name);
      status = EXIT_FAILURE;
      continue;
    }
    const std::size_t different = CountDifferentPixels(reference, image, 32);
    if (different > testCase.AllowedPixels)
    {
      vtkLog(ERROR,
        "" << different << " of " << pixelCount << " pixels differ with " << testCase.Name
           << " (allowed " << testCase.AllowedPixels << ", the sphere covers " << spherePixels
           << "); the translucent fragments are not composited as they are without a render pass");
      status = EXIT_FAILURE;
    }
    else
    {
      vtkLog(INFO,
        "" << testCase.Name << " matches the render without a render pass, " << different << " of "
           << pixelCount << " pixels differ");
    }
  }
  return status;
}
