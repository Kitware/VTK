// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

// New values in a texture image of unchanged size and format are written into the existing
// GPU texture, so the bind groups that use it stay valid; resizing the image replaces it.
// Render bundles are off so that only bind group rebuilds decide what is drawn.

#include "vtkActor.h"
#include "vtkCamera.h"
#include "vtkImageData.h"
#include "vtkLogger.h"
#include "vtkNew.h"
#include "vtkPlaneSource.h"
#include "vtkPointData.h"
#include "vtkPolyDataMapper.h"
#include "vtkProperty.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkUnsignedCharArray.h"
#include "vtkWebGPURenderTextureDeviceResource.h"
#include "vtkWebGPURenderer.h"
#include "vtkWebGPUTexture.h"

#include <cstdlib>

namespace
{
bool Check(vtkRenderWindow* window, int expected, const char* label)
{
  window->Render();
  vtkNew<vtkUnsignedCharArray> pixels;
  window->GetRGBACharPixelData(50, 50, 50, 50, /*front=*/1, pixels);
  const int value = pixels->GetValue(0);
  if (value < expected - 20 || value > expected + 20)
  {
    vtkLog(ERROR, "Check '" << label << "': expected " << expected << ", got " << value);
    return false;
  }
  return true;
}
}

int TestWebGPUTextureDataUpdates(int, char*[])
{
  vtkNew<vtkImageData> image;
  image->SetDimensions(16, 16, 1);
  vtkNew<vtkUnsignedCharArray> colors;
  colors->SetNumberOfComponents(3);
  colors->SetNumberOfTuples(16 * 16);
  colors->Fill(0);
  image->GetPointData()->SetScalars(colors);

  // Mipmaps exercise every texture parameter that a reload sets.
  vtkNew<vtkWebGPUTexture> texture;
  texture->InterpolateOn();
  texture->MipmapOn();
  texture->SetInputData(image);

  vtkNew<vtkPlaneSource> plane;
  vtkNew<vtkPolyDataMapper> mapper;
  mapper->SetInputConnection(plane->GetOutputPort());
  vtkNew<vtkActor> actor;
  actor->SetMapper(mapper);
  actor->SetTexture(texture);
  actor->GetProperty()->LightingOff();

  vtkNew<vtkRenderer> renderer;
  auto* webgpuRenderer = vtkWebGPURenderer::SafeDownCast(renderer);
  if (!webgpuRenderer)
  {
    vtkLog(ERROR, "The renderer is not a vtkWebGPURenderer.");
    return EXIT_FAILURE;
  }
  webgpuRenderer->UseRenderBundlesOff();
  renderer->AddActor(actor);
  renderer->GetActiveCamera()->ParallelProjectionOn();
  renderer->ResetCamera();

  vtkNew<vtkRenderWindow> window;
  window->SetWindowName(__func__);
  window->SetMultiSamples(0);
  window->SetSize(100, 100);
  window->AddRenderer(renderer);

  if (!Check(window, 0, "first render"))
  {
    return EXIT_FAILURE;
  }
  auto deviceResource = texture->GetDeviceResource();
  if (!deviceResource)
  {
    vtkLog(ERROR, "The texture has no device resource after the first render.");
    return EXIT_FAILURE;
  }
  const vtkMTimeType loaded = deviceResource->GetMTime();

  bool ok = true;
  colors->Fill(255);
  colors->Modified();
  ok &= Check(window, 255, "after filling the image with white");
  if (deviceResource->GetMTime() != loaded)
  {
    vtkLog(ERROR, "Writing new values replaced the GPU texture, view or sampler.");
    ok = false;
  }

  image->SetDimensions(32, 32, 1);
  colors->SetNumberOfTuples(32 * 32);
  colors->Fill(128);
  colors->Modified();
  ok &= Check(window, 128, "after resizing the image in place");
  if (deviceResource->GetMTime() == loaded)
  {
    vtkLog(ERROR, "Resizing the image did not replace the GPU texture.");
    ok = false;
  }
  return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}
