// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

// Checks that the skybox blur can be turned off and on again, and that a renderer with a blurred
// skybox shows the same image with a gradient background, which the skybox hides, and inside a
// tone mapping pass that does not change colors.

#include "vtkActor.h"
#include "vtkCameraPass.h"
#include "vtkHDRReader.h"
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
#include "vtkTestUtilities.h"
#include "vtkTexture.h"
#include "vtkToneMappingPass.h"
#include "vtkUnsignedCharArray.h"

#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

namespace
{
std::vector<unsigned char> Capture(vtkRenderWindow* window)
{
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

int TestSkyboxBlurToggle(int argc, char* argv[])
{
  const std::string fileName =
    vtkTestUtilities::ExpandDataFileName(argc, argv, "Data/spiaggia_di_mondello_1k.hdr");
  vtkNew<vtkHDRReader> reader;
  reader->SetFileName(fileName.c_str());
  vtkNew<vtkTexture> texture;
  texture->SetColorModeToDirectScalars();
  texture->InterpolateOn();
  texture->SetInputConnection(reader->GetOutputPort());

  vtkNew<vtkSphereSource> sphere;
  sphere->SetThetaResolution(50);
  sphere->SetPhiResolution(50);
  vtkNew<vtkPolyDataMapper> mapper;
  mapper->SetInputConnection(sphere->GetOutputPort());
  vtkNew<vtkActor> actor;
  actor->SetMapper(mapper);
  actor->GetProperty()->SetInterpolationToPBR();
  actor->GetProperty()->SetColor(1.0, 0.0, 0.0);
  actor->GetProperty()->SetRoughness(0.0);

  vtkNew<vtkSkybox> skybox;
  skybox->SetTexture(texture);
  skybox->SetProjectionToSphere();

  vtkNew<vtkRenderer> renderer;
  renderer->UseImageBasedLightingOn();
  renderer->SetEnvironmentTexture(texture);
  renderer->SetSkyboxBlurRadius(40.0f);
  renderer->AddActor(actor);
  renderer->AddActor(skybox);
  vtkNew<vtkRenderWindow> window;
  window->SetSize(300, 300);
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
  renderer->SkyboxBlurEnabledOff();
  success &= Check("Blur turned off", Capture(window), sharp, 1);
  renderer->SkyboxBlurEnabledOn();
  success &= Check("Blur turned on again", Capture(window), blurred, 1);
  renderer->GradientBackgroundOn();
  success &= Check("With a gradient background", Capture(window), blurred, 1);
  renderer->GradientBackgroundOff();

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
  success &= Check("Inside a tone mapping pass", Capture(window), blurred, 2);

  toneMapping->ReleaseGraphicsResources(window);
  renderer->SetPass(nullptr);
  return success ? EXIT_SUCCESS : EXIT_FAILURE;
}
