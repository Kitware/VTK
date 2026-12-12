// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
// Checks that the Slang programs draw the shadows of the renderer as the WGSL shaders do, and that
// a user's module changes them through the shadow() hook of IShaderHooks.

#include "vtkActor.h"
#include "vtkCamera.h"
#include "vtkCommand.h"
#include "vtkCubeSource.h"
#include "vtkLight.h"
#include "vtkNew.h"
#include "vtkPlaneSource.h"
#include "vtkPolyDataMapper.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkSlangShaderManager.h"
#include "vtkTestErrorObserver.h"
#include "vtkTesting.h"
#include "vtkUniforms.h"
#include "vtkUnsignedCharArray.h"
#include "vtkWebGPURenderWindow.h"
#include "vtkWebGPUShaderProperty.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

namespace
{
const char* Hooks = R"(
module shadow_hooks;
import slangkit_hooks;
// Leaves some of the light in the shadows.
public struct Soften : IShaderHooks {
  float floor;
  public override void shadow(inout ShadowContext s) {
    if (s.mapped)
      s.visibility = max(s.visibility, floor);
  }
};
// Removes the shadows of the first light from the surfaces that face it.
public struct Facing : IShaderHooks {
  public override void shadow(inout ShadowContext s) {
    if (s.mapped && s.lightIndex == 0u && dot(s.normalVC, s.lightDirection) > 0.8f)
      s.visibility = 1.f;
  }
};
)";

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

// Mean of the color channels of the pixel that shows a position of the scene.
double Probe(vtkRenderWindow* window, vtkRenderer* renderer, double x, double y, double z)
{
  const std::vector<unsigned char> pixels = ::Capture(window);
  renderer->SetWorldPoint(x, y, z, 1.0);
  renderer->WorldToDisplay();
  const double* display = renderer->GetDisplayPoint();
  const auto column = static_cast<std::size_t>(std::lround(display[0]));
  const auto row = static_cast<std::size_t>(std::lround(display[1]));
  const std::size_t i = 4 * (row * static_cast<std::size_t>(window->GetSize()[0]) + column);
  return (pixels[i] + pixels[i + 1] + pixels[i + 2]) / 3.0;
}
}

int TestSlangShadows(int, char*[])
{
  vtkNew<vtkRenderWindow> window;
  if (vtkWebGPURenderWindow::SafeDownCast(window) == nullptr)
  {
    std::cerr << "This test needs the WebGPU rendering backend.\n";
    return EXIT_FAILURE;
  }
  if (!vtkSlangShaderManager::IsSlangAvailable())
  {
    std::cout << "Slang is unavailable; skipping.\n";
    return VTK_SKIP_RETURN_CODE;
  }
  const bool hasShadowHook =
    vtkSlangShaderManager::GetLibraryModuleSource("slangkit_hooks").find("ShadowContext") !=
    std::string::npos;

  // A plane at z = 0 and a unit cube that floats above its center. The light shines down and
  // toward -x, so the cube shadows the plane from x = -1.25 to x = 0.25.
  vtkNew<vtkPlaneSource> plane;
  plane->SetOrigin(-2.0, -2.0, 0.0);
  plane->SetPoint1(2.0, -2.0, 0.0);
  plane->SetPoint2(-2.0, 2.0, 0.0);
  vtkNew<vtkPolyDataMapper> planeMapper;
  planeMapper->SetInputConnection(plane->GetOutputPort());
  vtkNew<vtkActor> ground;
  ground->SetMapper(planeMapper);

  vtkNew<vtkCubeSource> cubeSource;
  cubeSource->SetCenter(0.0, 0.0, 1.0);
  vtkNew<vtkPolyDataMapper> cubeMapper;
  cubeMapper->SetInputConnection(cubeSource->GetOutputPort());
  vtkNew<vtkActor> cube;
  cube->SetMapper(cubeMapper);

  vtkNew<vtkLight> light;
  light->SetPosition(1.0, 0.0, 2.0);
  light->SetFocalPoint(0.0, 0.0, 0.0);

  vtkNew<vtkRenderer> renderer;
  renderer->AddActor(ground);
  renderer->AddActor(cube);
  renderer->AddLight(light);
  renderer->UseShadowsOn();
  window->SetSize(300, 300);
  window->SetMultiSamples(0);
  window->SetShowWindow(false);
  window->SetUseOffScreenBuffers(true);
  window->AddRenderer(renderer);

  vtkCamera* camera = renderer->GetActiveCamera();
  camera->SetPosition(-6.0, 6.0, 8.0);
  camera->SetFocalPoint(0.0, 0.0, 0.0);
  camera->SetViewUp(0.0, 0.0, 1.0);
  renderer->ResetCameraClippingRange();

  bool success = true;
  const std::vector<unsigned char> wgsl = ::Capture(window);
  const double shadowed = ::Probe(window, renderer, -0.9, 0.0, 0.0);
  const double lit = ::Probe(window, renderer, 1.5, 0.0, 0.0);
  if (lit < 150.0 || shadowed > 0.25 * lit)
  {
    std::cerr << "The WGSL shaders do not shadow the plane: " << shadowed << " of " << lit << ".\n";
    success = false;
  }

  vtkNew<vtkTest::ErrorObserver> observer;
  planeMapper->AddObserver(vtkCommand::WarningEvent, observer);
  planeMapper->AddObserver(vtkCommand::ErrorEvent, observer);
  cubeMapper->AddObserver(vtkCommand::WarningEvent, observer);
  cubeMapper->AddObserver(vtkCommand::ErrorEvent, observer);
  auto* groundProperty = vtkWebGPUShaderProperty::SafeDownCast(ground->GetShaderProperty());
  auto* cubeProperty = vtkWebGPUShaderProperty::SafeDownCast(cube->GetShaderProperty());
  groundProperty->UseSlangOn();
  cubeProperty->UseSlangOn();
  const int difference = ::MaxDifference(::Capture(window), wgsl);
  if (difference > 2)
  {
    std::cerr << "The Slang programs draw shadows that differ from those of the WGSL shaders by "
              << difference << " levels.\n";
    success = false;
  }
  if (!hasShadowHook)
  {
    // The mappers say that they fall back to the WGSL shaders, which drew the image above.
    if (!observer->GetWarning() ||
      observer->GetWarningMessage().find("shadow() hook") == std::string::npos)
    {
      std::cerr << "No warning about the SlangKit library that has no shadow() hook.\n";
      success = false;
    }
    std::cout << "This SlangKit library has no shadow() hook; skipping the hook checks.\n";
    return success ? EXIT_SUCCESS : EXIT_FAILURE;
  }
  if (observer->GetWarning() || observer->GetError())
  {
    std::cerr << "The Slang programs with shadows reported: " << observer->GetWarningMessage()
              << observer->GetErrorMessage() << "\n";
    success = false;
  }

  // The shadow() hook sees the visibility of the light before the lighting model does.
  groundProperty->SetSlangModule(Hooks);
  groundProperty->SetSlangSpecialization("IShaderHooks", "Soften");
  groundProperty->GetFragmentCustomUniforms()->SetUniformf("hooks.floor", 0.5f);
  const double softened = ::Probe(window, renderer, -0.9, 0.0, 0.0);
  if (std::abs(softened - 0.5 * lit) > 0.1 * lit)
  {
    std::cerr << "The shadow() hook did not leave half of the light in the shadow: " << softened
              << " of " << lit << ".\n";
    success = false;
  }
  if (std::abs(::Probe(window, renderer, 1.5, 0.0, 0.0) - lit) > 3.0)
  {
    std::cerr << "The shadow() hook changed the plane outside the shadow.\n";
    success = false;
  }
  groundProperty->GetFragmentCustomUniforms()->SetUniformf("hooks.floor", 0.0f);
  if (std::abs(::Probe(window, renderer, -0.9, 0.0, 0.0) - shadowed) > 3.0)
  {
    std::cerr << "A shadow() hook that changes nothing changed the shadow.\n";
    success = false;
  }

  // The hook gets the light, the normal and whether the light has a shadow map at the position.
  groundProperty->GetFragmentCustomUniforms()->RemoveAllUniforms();
  groundProperty->SetSlangSpecialization("IShaderHooks", "Facing");
  if (std::abs(::Probe(window, renderer, -0.9, 0.0, 0.0) - lit) > 3.0)
  {
    std::cerr << "The shadow() hook did not get the light and the normal of the plane.\n";
    success = false;
  }
  if (observer->GetError())
  {
    std::cerr << "The shadow() hooks reported: " << observer->GetErrorMessage() << "\n";
    success = false;
  }
  return success ? EXIT_SUCCESS : EXIT_FAILURE;
}
