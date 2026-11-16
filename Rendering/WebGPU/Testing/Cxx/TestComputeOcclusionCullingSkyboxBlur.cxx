// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

// Checks that a renderer with a blurred skybox and the occlusion culler draws its frame. The culler
// makes the renderer record the frame once to fill the depth buffer, and the renderer then records
// it again without drawing the background. The image must match the one rendered without the
// culler, also inside a clamp tone mapping pass, which does not change colors within [0, 1].

#include "vtkActor.h"
#include "vtkCameraPass.h"
#include "vtkCullerCollection.h"
#include "vtkImageData.h"
#include "vtkLightsPass.h"
#include "vtkNew.h"
#include "vtkOpaquePass.h"
#include "vtkPolyDataMapper.h"
#include "vtkProperty.h"
#include "vtkRenderPassCollection.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkSequencePass.h"
#include "vtkSkybox.h"
#include "vtkSphereSource.h"
#include "vtkTexture.h"
#include "vtkToneMappingPass.h"
#include "vtkUnsignedCharArray.h"
#include "vtkWebGPUComputeOcclusionCuller.h"
#include "vtkWebGPURenderWindow.h"
#include "vtkWebGPURenderer.h"

#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

namespace
{
std::vector<unsigned char> Capture(vtkRenderWindow* window)
{
  // The culler only records the frame first when props were visible in the previous one.
  window->Render();
  window->Render();
  const int* size = window->GetSize();
  vtkNew<vtkUnsignedCharArray> pixels;
  window->GetRGBACharPixelData(0, 0, size[0] - 1, size[1] - 1, 0, pixels);
  return std::vector<unsigned char>(
    pixels->GetPointer(0), pixels->GetPointer(0) + pixels->GetNumberOfValues());
}

// Largest difference over the color channels, in levels.
int MaxDifference(const std::vector<unsigned char>& a, const std::vector<unsigned char>& b)
{
  int difference = 0;
  for (std::size_t i = 0; i < a.size(); ++i)
  {
    if (i % 4 != 3)
    {
      difference = std::max(difference, std::abs(int(a[i]) - int(b[i])));
    }
  }
  return difference;
}

bool Check(const std::string& name, const std::vector<unsigned char>& value,
  const std::vector<unsigned char>& expected, int tolerance)
{
  const int difference = MaxDifference(value, expected);
  if (difference > tolerance)
  {
    std::cerr << name << ": the image differs by " << difference << " levels." << std::endl;
    return false;
  }
  return true;
}
}

int TestComputeOcclusionCullingSkyboxBlur(int, char*[])
{
  // A checkerboard, which the blur turns into an almost uniform color.
  vtkNew<vtkImageData> image;
  image->SetDimensions(256, 128, 1);
  image->AllocateScalars(VTK_UNSIGNED_CHAR, 3);
  auto* texels = static_cast<unsigned char*>(image->GetScalarPointer());
  for (int j = 0; j < 128; ++j)
  {
    for (int i = 0; i < 256; ++i)
    {
      const bool dark = ((i / 16) + (j / 16)) % 2 != 0;
      unsigned char* texel = texels + 3 * (j * 256 + i);
      texel[0] = dark ? 40 : 230;
      texel[1] = dark ? 90 : 60;
      texel[2] = dark ? 220 : 40;
    }
  }
  vtkNew<vtkTexture> texture;
  texture->SetInputData(image);
  texture->InterpolateOn();
  texture->RepeatOn();
  vtkNew<vtkSkybox> skybox;
  skybox->SetTexture(texture);
  skybox->SetProjectionToSphere();

  vtkNew<vtkRenderWindow> window;
  window->SetMultiSamples(0);
  window->SetSize(300, 300);
  // The occlusion culler uses the resources of the render window.
  window->Initialize();

  vtkNew<vtkSphereSource> sphere;
  vtkNew<vtkPolyDataMapper> mapper;
  mapper->SetInputConnection(sphere->GetOutputPort());
  vtkNew<vtkActor> actor;
  actor->SetMapper(mapper);
  actor->GetProperty()->SetColor(1.0, 0.7, 0.4);

  vtkNew<vtkRenderer> renderer;
  renderer->AddActor(actor);
  renderer->AddActor(skybox);
  renderer->SetSkyboxBlurRadius(40.0f);
  renderer->ResetCamera();
  renderer->GetCullers()->RemoveAllItems();
  // Render bundles would replay every prop and leave nothing for the culler to do.
  vtkWebGPURenderer::SafeDownCast(renderer)->UseRenderBundlesOff();
  window->AddRenderer(renderer);

  bool success = true;
  const std::vector<unsigned char> sharp = Capture(window);
  renderer->SkyboxBlurEnabledOn();
  const std::vector<unsigned char> blurred = Capture(window);
  if (MaxDifference(blurred, sharp) < 32)
  {
    std::cerr << "The blur barely changed the skybox." << std::endl;
    success = false;
  }

  vtkNew<vtkWebGPUComputeOcclusionCuller> culler;
  culler->SetRenderWindow(vtkWebGPURenderWindow::SafeDownCast(window));
  renderer->GetCullers()->AddItem(culler);
  success &= Check("With the occlusion culler", Capture(window), blurred, 1);

  vtkNew<vtkLightsPass> lights;
  vtkNew<vtkOpaquePass> opaque;
  vtkNew<vtkRenderPassCollection> passes;
  passes->AddItem(lights);
  passes->AddItem(opaque);
  vtkNew<vtkSequencePass> sequence;
  sequence->SetPasses(passes);
  vtkNew<vtkCameraPass> camera;
  camera->SetDelegatePass(sequence);
  vtkNew<vtkToneMappingPass> toneMapping;
  toneMapping->SetToneMappingType(vtkToneMappingPass::Clamp);
  toneMapping->SetDelegatePass(camera);
  renderer->SetPass(toneMapping);
  success &=
    Check("With the occlusion culler and a tone mapping pass", Capture(window), blurred, 2);

  toneMapping->ReleaseGraphicsResources(window);
  renderer->SetPass(nullptr);
  return success ? EXIT_SUCCESS : EXIT_FAILURE;
}
