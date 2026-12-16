// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
// vtkWebGPUShaderProperty's interactive fragment uniforms replace the fragment custom
// uniforms of the same names while the render window's desired update rate is at least
// the property's InteractiveUpdateRate, and only then. A mapper switched to another
// property of the same layout, or back to the actor's, uploads that property's uniforms
// however old they are.

#include "vtkActor.h"
#include "vtkNew.h"
#include "vtkPlaneSource.h"
#include "vtkPolyDataMapper.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkSlangShaderManager.h"
#include "vtkTesting.h"
#include "vtkUniforms.h"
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
constexpr int Size = 64;

const char* Module = R"(
module tinted;
import slangkit_hooks;
public struct Tinted : IShaderHooks {
  float3 tint;
  float alpha;
  public override void lit(inout FragmentContext f) {
    f.color = float4(tint * alpha, 1.f);
  }
};
)";

int Fail(const std::string& what)
{
  std::cerr << "FAILED: " << what << "\n";
  return EXIT_FAILURE;
}

std::array<int, 3> Centre(vtkRenderWindow* window)
{
  vtkNew<vtkUnsignedCharArray> pixels;
  window->GetPixelData(Size / 2, Size / 2, Size / 2, Size / 2, 1, pixels);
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

int TestSlangInteractiveUniforms(int, char*[])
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
  window->SetSize(Size, Size);
  window->SetShowWindow(false);
  window->SetUseOffScreenBuffers(true);

  vtkNew<vtkPlaneSource> plane;
  vtkNew<vtkPolyDataMapper> mapper;
  mapper->SetInputConnection(plane->GetOutputPort());
  vtkNew<vtkActor> actor;
  actor->SetMapper(mapper);
  vtkNew<vtkRenderer> renderer;
  renderer->AddActor(actor);
  window->AddRenderer(renderer);
  renderer->ResetCamera();

  // A property for the mapper, made before the actor's is set: its uniforms are older.
  const float blue[3] = { 0.f, 0.f, 1.f };
  vtkNew<vtkWebGPUShaderProperty> older;
  older->SetSlangModule(Module);
  older->SetSlangSpecialization("IShaderHooks", "Tinted");
  older->GetFragmentCustomUniforms()->SetUniform3f("hooks.tint", blue);
  older->GetFragmentCustomUniforms()->SetUniformf("hooks.alpha", 1.f);

  auto* property = vtkWebGPUShaderProperty::SafeDownCast(actor->GetShaderProperty());
  property->SetSlangModule(Module);
  property->SetSlangSpecialization("IShaderHooks", "Tinted");
  const float red[3] = { 1.f, 0.f, 0.f };
  const float green[3] = { 0.f, 1.f, 0.f };
  property->GetFragmentCustomUniforms()->SetUniform3f("hooks.tint", red);
  property->GetFragmentCustomUniforms()->SetUniformf("hooks.alpha", 1.f);
  // Only the tint changes while interacting; alpha keeps its fragment value.
  property->GetInteractiveFragmentCustomUniforms()->SetUniform3f("hooks.tint", green);
  property->SetInteractiveUpdateRate(5.0);

  window->SetDesiredUpdateRate(0.0001);
  window->Render();
  if (!Is(Centre(window), 255, 0, 0))
  {
    return Fail("a still render does not use the fragment uniforms: " + Text(Centre(window)));
  }
  window->SetDesiredUpdateRate(15.0);
  window->Render();
  if (!Is(Centre(window), 0, 255, 0))
  {
    return Fail(
      "an interactive render does not use the interactive uniforms: " + Text(Centre(window)));
  }
  // Below the property's rate, a render is still.
  window->SetDesiredUpdateRate(2.0);
  window->Render();
  if (!Is(Centre(window), 255, 0, 0))
  {
    return Fail("a render below InteractiveUpdateRate uses the interactive uniforms: " +
      Text(Centre(window)));
  }
  // A fragment uniform changed while still is used once still again.
  property->GetFragmentCustomUniforms()->SetUniformf("hooks.alpha", 0.5f);
  window->SetDesiredUpdateRate(15.0);
  window->Render();
  if (!Is(Centre(window), 0, 128, 0) && !Is(Centre(window), 0, 127, 0))
  {
    return Fail(
      "an interactive render does not keep the other fragment uniforms: " + Text(Centre(window)));
  }

  // The mapper's own property, of the same layout, its uniforms older than the last upload.
  window->SetDesiredUpdateRate(0.0001);
  window->Render();
  auto* wgpuMapper = vtkWebGPUPolyDataMapper::SafeDownCast(mapper);
  wgpuMapper->SetSlangShaderProperty(older);
  window->Render();
  if (!Is(Centre(window), 0, 0, 255))
  {
    return Fail("the mapper's property's uniforms were not uploaded: " + Text(Centre(window)));
  }
  // Back to the actor's.
  wgpuMapper->SetSlangShaderProperty(nullptr);
  window->Render();
  if (!Is(Centre(window), 128, 0, 0) && !Is(Centre(window), 127, 0, 0))
  {
    return Fail("the actor's uniforms were not uploaded again: " + Text(Centre(window)));
  }
  return EXIT_SUCCESS;
}
