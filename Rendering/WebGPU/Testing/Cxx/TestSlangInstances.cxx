// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
// vtkWebGPUPolyDataMapper::SetNumberOfInstances draws a template's polygons several
// times, each instance placed and coloured by Slang hooks from its instanceId, and
// SetDrawnBounds gives the bounds of what is drawn.

#include "vtkActor.h"
#include "vtkCamera.h"
#include "vtkNew.h"
#include "vtkPlaneSource.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkSlangShaderManager.h"
#include "vtkTesting.h"
#include "vtkUnsignedCharArray.h"
#include "vtkWebGPUPolyDataMapper.h"
#include "vtkWebGPURenderWindow.h"
#include "vtkWebGPUShaderProperty.h"

#include <array>
#include <cstdlib>
#include <iostream>
#include <string>

namespace
{
constexpr int Width = 300;
constexpr int Height = 100;

// Instance k of the template moves by (k - 1) * 0.6 along x and is red, green or blue.
const char* Module = R"(
module instances;
import slangkit_hooks;
public struct Instances : IShaderHooks {
  public override void vertex(inout VertexContext v) {
    v.positionMC.x += (float(v.instanceId) - 1.f) * 0.6f;
  }
  public override void color(inout FragmentContext f) {
    f.diffuseColor = float3(f.instanceId == 0u ? 1.f : 0.f, f.instanceId == 1u ? 1.f : 0.f,
      f.instanceId == 2u ? 1.f : 0.f);
  }
  public override void lit(inout FragmentContext f) {
    f.color = float4(f.diffuseColor, 1.f);
  }
};
)";

int Fail(const std::string& what)
{
  std::cerr << "FAILED: " << what << "\n";
  return EXIT_FAILURE;
}

std::array<int, 3> Pixel(vtkRenderWindow* window, int x, int y)
{
  vtkNew<vtkUnsignedCharArray> pixels;
  window->GetPixelData(x, y, x, y, 1, pixels);
  return { pixels->GetValue(0), pixels->GetValue(1), pixels->GetValue(2) };
}

bool Is(const std::array<int, 3>& pixel, int r, int g, int b)
{
  return std::abs(pixel[0] - r) <= 1 && std::abs(pixel[1] - g) <= 1 && std::abs(pixel[2] - b) <= 1;
}

std::string Text(const std::array<int, 3>& pixel)
{
  return "(" + std::to_string(pixel[0]) + ", " + std::to_string(pixel[1]) + ", " +
    std::to_string(pixel[2]) + ")";
}
}

int TestSlangInstances(int, char*[])
{
  vtkNew<vtkRenderWindow> window;
  if (vtkWebGPURenderWindow::SafeDownCast(window) == nullptr)
  {
    return Fail("this test needs the WebGPU rendering backend");
  }
  if (!vtkSlangShaderManager::IsSlangAvailable())
  {
    std::cout << "Slang is unavailable; skipping.\n";
    return VTK_SKIP_RETURN_CODE;
  }
  window->SetSize(Width, Height);
  window->SetShowWindow(false);
  window->SetUseOffScreenBuffers(true);

  // The template: a square 0.2 wide at the origin.
  vtkNew<vtkPlaneSource> square;
  square->SetOrigin(-0.1, -0.1, 0.0);
  square->SetPoint1(0.1, -0.1, 0.0);
  square->SetPoint2(-0.1, 0.1, 0.0);
  vtkNew<vtkWebGPUPolyDataMapper> mapper;
  mapper->SetInputConnection(square->GetOutputPort());
  mapper->SetNumberOfInstances(3);
  mapper->SetDrawnBounds(-0.7, 0.7, -0.1, 0.1, 0.0, 0.0);
  vtkNew<vtkActor> actor;
  actor->SetMapper(mapper);
  auto* property = vtkWebGPUShaderProperty::SafeDownCast(actor->GetShaderProperty());
  property->SetSlangModule(Module);
  property->SetSlangSpecialization("IShaderHooks", "Instances");

  const double* bounds = mapper->GetBounds();
  if (bounds[0] != -0.7 || bounds[1] != 0.7 || bounds[2] != -0.1 || bounds[3] != 0.1)
  {
    return Fail("GetBounds() does not return the drawn bounds");
  }

  vtkNew<vtkRenderer> renderer;
  renderer->SetBackground(0, 0, 0);
  renderer->AddActor(actor);
  window->AddRenderer(renderer);
  // 100 pixels a unit: x = 150 + 100 * x_world, y = 50 + 100 * y_world.
  vtkCamera* camera = renderer->GetActiveCamera();
  camera->ParallelProjectionOn();
  camera->SetFocalPoint(0, 0, 0);
  camera->SetPosition(0, 0, 1);
  camera->SetViewUp(0, 1, 0);
  camera->SetParallelScale(0.5);
  renderer->ResetCameraClippingRange();
  window->Render();

  const std::array<std::array<int, 3>, 3> colors = { { { 255, 0, 0 }, { 0, 255, 0 },
    { 0, 0, 255 } } };
  for (int k = 0; k < 3; ++k)
  {
    const int x = 90 + 60 * k;
    if (!Is(Pixel(window, x, Height / 2), colors[k][0], colors[k][1], colors[k][2]))
    {
      return Fail("instance " + std::to_string(k) + " is not where its hook placed it: " +
        Text(Pixel(window, x, Height / 2)) + " at x = " + std::to_string(x));
    }
  }
  if (!Is(Pixel(window, 120, Height / 2), 0, 0, 0) || !Is(Pixel(window, 150, 80), 0, 0, 0))
  {
    return Fail("something is drawn between or above the instances");
  }

  // One instance: only the first (red, moved to the left).
  mapper->SetNumberOfInstances(1);
  window->Render();
  if (!Is(Pixel(window, 90, Height / 2), 255, 0, 0) || !Is(Pixel(window, 150, Height / 2), 0, 0, 0))
  {
    return Fail("with one instance, others are still drawn");
  }
  return EXIT_SUCCESS;
}
