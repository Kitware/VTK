// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "vtkActor.h"
#include "vtkCommand.h"
#include "vtkMatrix3x3.h"
#include "vtkNew.h"
#include "vtkPolyDataMapper.h"
#include "vtkProperty.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkSlangShaderManager.h"
#include "vtkSphereSource.h"
#include "vtkTestErrorObserver.h"
#include "vtkTesting.h"
#include "vtkUniforms.h"
#include "vtkUnsignedCharArray.h"
#include "vtkWebGPURenderWindow.h"
#include "vtkWebGPUShaderProperty.h"

#include <cstdlib>
#include <iostream>

namespace
{
constexpr int Size = 200;

const char* NormalColorsModule = R"(
module test_materials;
import slangkit_shading;
public struct NormalColors : IMaterial {
  public MaterialSample evaluate(SurfaceSample s) {
    MaterialSample m = HostDrivenMaterial().evaluate(s);
    m.baseColor = s.normal * 0.5f + 0.5f;
    m.ambientColor = 0.15f * m.baseColor;
    return m;
  }
};
public struct Tinted : IMaterial {
  float4 tint;
  float3x3 colorMatrix;
  float strength;
  public MaterialSample evaluate(SurfaceSample s) {
    MaterialSample m = HostDrivenMaterial().evaluate(s);
    m.baseColor = mul(colorMatrix, lerp(m.baseColor, tint.rgb, strength));
    m.ambientColor = float3(0.f);
    m.specularColor = float3(0.f);
    return m;
  }
};
)";

void Grab(vtkRenderWindow* renWin, vtkUnsignedCharArray* pixels)
{
  renWin->Render();
  renWin->GetPixelData(0, 0, Size - 1, Size - 1, 1, pixels);
}

double DifferingFraction(vtkUnsignedCharArray* a, vtkUnsignedCharArray* b, int threshold)
{
  const vtkIdType n = a->GetNumberOfTuples();
  const int comps = a->GetNumberOfComponents();
  vtkIdType differing = 0;
  for (vtkIdType i = 0; i < n; ++i)
  {
    int maxDiff = 0;
    for (int c = 0; c < 3; ++c)
    {
      const int d = std::abs(static_cast<int>(a->GetValue(i * comps + c)) -
        static_cast<int>(b->GetValue(i * comps + c)));
      maxDiff = d > maxDiff ? d : maxDiff;
    }
    differing += maxDiff > threshold ? 1 : 0;
  }
  return static_cast<double>(differing) / static_cast<double>(n);
}

int DominantChannel(vtkUnsignedCharArray* pixels, double ratio = 3.0)
{
  const vtkIdType center = (Size / 2) * Size + Size / 2;
  const int comps = pixels->GetNumberOfComponents();
  int rgb[3];
  for (int c = 0; c < 3; ++c)
  {
    rgb[c] = pixels->GetValue(center * comps + c);
  }
  for (int c = 0; c < 3; ++c)
  {
    if (rgb[c] > 60 && rgb[c] > ratio * rgb[(c + 1) % 3] && rgb[c] > ratio * rgb[(c + 2) % 3])
    {
      return c;
    }
  }
  std::cerr << "Center pixel: " << rgb[0] << ", " << rgb[1] << ", " << rgb[2] << "\n";
  return -1;
}
}

int TestSlangSurfaceShading(int, char*[])
{
  vtkNew<vtkRenderWindow> renWin;
  if (vtkWebGPURenderWindow::SafeDownCast(renWin) == nullptr)
  {
    std::cerr << "This test needs the WebGPU rendering backend.\n";
    return EXIT_FAILURE;
  }
  if (!vtkSlangShaderManager::IsSlangAvailable())
  {
    std::cout << "Slang is unavailable; skipping.\n";
    return VTK_SKIP_RETURN_CODE;
  }
  renWin->SetWindowName(__func__);
  renWin->SetMultiSamples(0);
  renWin->SetSize(Size, Size);
  renWin->SetShowWindow(false);
  renWin->SetUseOffScreenBuffers(true);

  vtkNew<vtkSphereSource> sphere;
  sphere->SetThetaResolution(32);
  sphere->SetPhiResolution(24);
  vtkNew<vtkPolyDataMapper> mapper;
  mapper->SetInputConnection(sphere->GetOutputPort());
  vtkNew<vtkActor> actor;
  actor->SetMapper(mapper);
  actor->GetProperty()->SetColor(0.9, 0.5, 0.2);
  actor->GetProperty()->SetSpecular(0.4);
  actor->GetProperty()->SetSpecularPower(30);
  vtkNew<vtkRenderer> renderer;
  renderer->AddActor(actor);
  renderer->SetBackground(0.1, 0.1, 0.15);
  renWin->AddRenderer(renderer);

  auto* shaderProperty = vtkWebGPUShaderProperty::SafeDownCast(actor->GetShaderProperty());
  if (!shaderProperty)
  {
    std::cerr << "Expected a vtkWebGPUShaderProperty.\n";
    return EXIT_FAILURE;
  }

  vtkNew<vtkUnsignedCharArray> templ, slangDefaults, overridden, restored;
  ::Grab(renWin, templ);

  shaderProperty->UseSlangOn();
  ::Grab(renWin, slangDefaults);
  const double defaultsDiff = ::DifferingFraction(templ, slangDefaults, 1);
  if (defaultsDiff > 0.001)
  {
    std::cerr << "Slang defaults differ from the WGSL template on " << 100 * defaultsDiff
              << "% of pixels.\n";
    return EXIT_FAILURE;
  }

  shaderProperty->SetSlangModule(NormalColorsModule);
  shaderProperty->SetSlangSpecialization("IMaterial", "NormalColors");
  ::Grab(renWin, overridden);
  const double overrideDiff = ::DifferingFraction(templ, overridden, 20);
  if (overrideDiff < 0.1)
  {
    std::cerr << "The IMaterial override changed only " << 100 * overrideDiff
              << "% of pixels; was it applied?\n";
    return EXIT_FAILURE;
  }

  vtkUniforms* uniforms = shaderProperty->GetFragmentCustomUniforms();
  const float green[4] = { 0.f, 1.f, 0.f, 1.f };
  vtkNew<vtkMatrix3x3> colorMatrix;
  uniforms->SetUniform4f("material.tint", green);
  uniforms->SetUniformMatrix("material.colorMatrix", colorMatrix);
  uniforms->SetUniformf("material.strength", 1.f);
  shaderProperty->SetSlangSpecialization("IMaterial", "Tinted");
  vtkNew<vtkUnsignedCharArray> tinted, permuted, untinted;
  ::Grab(renWin, tinted);
  if (::DominantChannel(tinted) != 1)
  {
    std::cerr << "The tint parameter was not applied (expected green).\n";
    return EXIT_FAILURE;
  }
  const double permutation[9] = { 0, 1, 0, 0, 0, 1, 1, 0, 0 };
  colorMatrix->DeepCopy(permutation);
  uniforms->SetUniformMatrix("material.colorMatrix", colorMatrix);
  ::Grab(renWin, permuted);
  if (::DominantChannel(permuted) != 2)
  {
    std::cerr << "The color matrix parameter was not applied as columns (expected blue).\n";
    return EXIT_FAILURE;
  }
  colorMatrix->Identity();
  uniforms->SetUniformMatrix("material.colorMatrix", colorMatrix);
  uniforms->RemoveUniform("material.strength");
  ::Grab(renWin, untinted);
  if (::DominantChannel(untinted, 1.5) != 0)
  {
    std::cerr << "An unset parameter should be zero (expected the orange actor color).\n";
    return EXIT_FAILURE;
  }
  vtkNew<vtkTest::ErrorObserver> actorObserver;
  actor->AddObserver(vtkCommand::WarningEvent, actorObserver);
  uniforms->SetUniformf("material.strenght", 1.f);
  ::Grab(renWin, untinted);
  if (!actorObserver->GetWarning() ||
    actorObserver->GetWarningMessage().find("material.strenght") == std::string::npos)
  {
    std::cerr << "A misspelled parameter name was not reported.\n";
    return EXIT_FAILURE;
  }
  uniforms->RemoveAllUniforms();

  vtkNew<vtkTest::ErrorObserver> mapperObserver;
  mapper->AddObserver(vtkCommand::ErrorEvent, mapperObserver);
  shaderProperty->SetSlangModule(R"(
module broken_materials;
import slangkit_shading;
public struct Broken : IMaterial {};
)");
  shaderProperty->SetSlangSpecialization("IMaterial", "Broken");
  vtkNew<vtkUnsignedCharArray> broken;
  ::Grab(renWin, broken);
  if (!mapperObserver->GetError() ||
    mapperObserver->GetErrorMessage().find("using the program's default types") ==
      std::string::npos)
  {
    std::cerr << "An override that does not compile was not reported as falling back to the "
                 "default types.\n";
    return EXIT_FAILURE;
  }
  std::cout << "Expected error: " << mapperObserver->GetErrorMessage() << "\n";
  const double brokenDiff = ::DifferingFraction(templ, broken, 1);
  if (brokenDiff > 0.001)
  {
    std::cerr << "A broken override did not fall back to the template (" << 100 * brokenDiff
              << "% of pixels differ).\n";
    return EXIT_FAILURE;
  }

  shaderProperty->RemoveAllSlangSpecializations();
  shaderProperty->SetSlangModule(nullptr);
  shaderProperty->UseSlangOff();
  ::Grab(renWin, restored);
  const double restoredDiff = ::DifferingFraction(templ, restored, 1);
  if (restoredDiff > 0.001)
  {
    std::cerr << "Removing the override did not restore the template image (" << 100 * restoredDiff
              << "% of pixels differ).\n";
    return EXIT_FAILURE;
  }

  actor->GetProperty()->SetInterpolationToPBR();
  vtkNew<vtkUnsignedCharArray> pbrTemplate, pbrSlang;
  ::Grab(renWin, pbrTemplate);
  vtkNew<vtkTest::ErrorObserver> pbrObserver;
  mapper->AddObserver(vtkCommand::WarningEvent, pbrObserver);
  shaderProperty->SetSlangModule(NormalColorsModule);
  shaderProperty->SetSlangSpecialization("IMaterial", "NormalColors");
  ::Grab(renWin, pbrSlang);
  if (!pbrObserver->GetWarning() ||
    pbrObserver->GetWarningMessage().find("PBR interpolation is not supported") ==
      std::string::npos)
  {
    std::cerr << "A Slang override on a PBR actor was not reported.\n";
    return EXIT_FAILURE;
  }
  const double pbrDiff = ::DifferingFraction(pbrTemplate, pbrSlang, 1);
  if (pbrDiff > 0.001)
  {
    std::cerr << "A PBR actor with a Slang override did not keep its WGSL shaders ("
              << 100 * pbrDiff << "% of pixels differ).\n";
    return EXIT_FAILURE;
  }
  return EXIT_SUCCESS;
}
