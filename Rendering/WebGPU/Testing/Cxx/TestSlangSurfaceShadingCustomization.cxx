// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "vtkActor.h"
#include "vtkCommand.h"
#include "vtkNew.h"
#include "vtkPlaneSource.h"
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
#include <filesystem>
#include <fstream>
#include <iostream>

namespace
{
constexpr int Size = 200;

const char* Module = R"(
module customization;
import slangkit_shading;
public struct Shift : IVertexModifier {
  float offset;
  public VertexSample modify(VertexSample v) { v.position.x += offset; return v; }
};
public struct Flip : INormalModifier {
  public float3 normal(SurfaceSample s) { return -s.normal; }
};
public struct RightHalfCut : ISurfaceOutput {
  public bool keep(SurfaceSample s) { return s.position.x < 0.f; }
  public float4 finish(float4 c, MaterialSample m, SurfaceSample s) { return c; }
  public float depth(float d, SurfaceSample s) { return d; }
};
public struct Farthest : ISurfaceOutput {
  public bool keep(SurfaceSample s) { return true; }
  public float4 finish(float4 c, MaterialSample m, SurfaceSample s) { return c; }
  public float depth(float d, SurfaceSample s) { return 1.f; }
};
)";

const char* Hooks = R"(
module customization_hooks;
import slangkit_hooks;
public struct Paint : IShaderHooks {
  float3 tint;
  public override void color(inout FragmentContext f) {
    f.diffuseColor = tint;
    f.ambientColor = float3(0.f);
  }
};
public struct Shove : IShaderHooks {
  float shiftX;
  public override void vertex(inout VertexContext v) { v.positionMC.x += shiftX; }
};
public struct ShoveClip : IShaderHooks {
  public override void position(inout VertexContext v) { v.positionClip.x += 10.f * v.positionClip.w; }
};
public struct HalfClip : IShaderHooks {
  public override bool clip(inout FragmentContext f) { return f.positionVC.x < 0.f; }
};
public struct Far : IShaderHooks {
  public override void output(inout FragmentContext f) { f.depth = 1.f; }
};
)";

struct Pixel
{
  int R, G, B;
};

Pixel Grab(
  vtkRenderWindow* renWin, vtkUnsignedCharArray* pixels, int x = Size / 2, int y = Size / 2)
{
  renWin->Render();
  renWin->GetPixelData(0, 0, Size - 1, Size - 1, 1, pixels);
  const vtkIdType i = (static_cast<vtkIdType>(y) * Size + x) * pixels->GetNumberOfComponents();
  return { pixels->GetValue(i), pixels->GetValue(i + 1), pixels->GetValue(i + 2) };
}

Pixel At(vtkUnsignedCharArray* pixels, int x, int y)
{
  const vtkIdType i = (static_cast<vtkIdType>(y) * Size + x) * pixels->GetNumberOfComponents();
  return { pixels->GetValue(i), pixels->GetValue(i + 1), pixels->GetValue(i + 2) };
}

bool Dominant(const Pixel& p, int channel)
{
  const int c[3] = { p.R, p.G, p.B };
  return c[channel] > 60 && c[channel] > 3 * c[(channel + 1) % 3] &&
    c[channel] > 3 * c[(channel + 2) % 3];
}

bool Near(const Pixel& a, const Pixel& b, int tolerance = 2)
{
  return std::abs(a.R - b.R) <= tolerance && std::abs(a.G - b.G) <= tolerance &&
    std::abs(a.B - b.B) <= tolerance;
}

int Fail(const char* what, const Pixel& p)
{
  std::cerr << "FAILED: " << what << " (pixel " << p.R << ", " << p.G << ", " << p.B << ")\n";
  return EXIT_FAILURE;
}
}

int TestSlangSurfaceShadingCustomization(int, char*[])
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
  renWin->SetMultiSamples(0);
  renWin->SetSize(Size, Size);
  renWin->SetShowWindow(false);
  renWin->SetUseOffScreenBuffers(true);
  vtkNew<vtkRenderer> renderer;
  renderer->SetBackground(0.f, 0.f, 0.f);
  renWin->AddRenderer(renderer);

  vtkNew<vtkSphereSource> sphere;
  sphere->SetThetaResolution(32);
  sphere->SetPhiResolution(24);
  vtkNew<vtkPolyDataMapper> mapper;
  mapper->SetInputConnection(sphere->GetOutputPort());
  vtkNew<vtkActor> actor;
  actor->SetMapper(mapper);
  actor->GetProperty()->SetColor(0.9, 0.9, 0.9);
  renderer->AddActor(actor);

  vtkNew<vtkPlaneSource> plane;
  plane->SetOrigin(-2, -2, -1);
  plane->SetPoint1(2, -2, -1);
  plane->SetPoint2(-2, 2, -1);
  vtkNew<vtkPolyDataMapper> planeMapper;
  planeMapper->SetInputConnection(plane->GetOutputPort());
  vtkNew<vtkActor> planeActor;
  planeActor->SetMapper(planeMapper);
  planeActor->GetProperty()->SetColor(0.1, 0.1, 0.8);
  planeActor->GetProperty()->LightingOff();
  renderer->AddActor(planeActor);
  renderer->ResetCamera();

  auto* sp = vtkWebGPUShaderProperty::SafeDownCast(actor->GetShaderProperty());
  vtkNew<vtkUnsignedCharArray> pixels, templ;
  const Pixel original = Grab(renWin, templ);
  const Pixel background = At(templ, 50, Size / 2);
  if (!Dominant(background, 2) || Near(original, background))
  {
    return Fail("the scene is not set up as expected", original);
  }

  sp->SetSlangModule(Module);
  sp->SetSlangSpecialization("IVertexModifier", "Shift");
  sp->GetVertexCustomUniforms()->SetUniformf("vertex.offset", 10.f);
  if (!Near(Grab(renWin, pixels), background))
  {
    return Fail("IVertexModifier with a vertex custom uniform did not move the sphere away",
      At(pixels, Size / 2, Size / 2));
  }
  sp->GetVertexCustomUniforms()->SetUniformf("vertex.offset", 0.f);
  if (!Near(Grab(renWin, pixels), original))
  {
    return Fail("IVertexModifier with a zero offset changed the image", At(pixels, 100, 100));
  }
  // A field has one value for both stages: the fragment value wins, with a warning.
  vtkNew<vtkTest::ErrorObserver> actorObserver;
  actor->AddObserver(vtkCommand::WarningEvent, actorObserver);
  sp->GetVertexCustomUniforms()->SetUniformf("vertex.offset", 10.f);
  sp->GetFragmentCustomUniforms()->SetUniformf("vertex.offset", 0.f);
  if (!Near(Grab(renWin, pixels), original) || !actorObserver->GetWarning() ||
    actorObserver->GetWarningMessage().find("both fragment and vertex") == std::string::npos ||
    actorObserver->GetWarningMessage().find("'vertex.offset'") == std::string::npos)
  {
    return Fail("a field set in both stages did not take the fragment value with a warning",
      At(pixels, 100, 100));
  }
  actor->RemoveObserver(actorObserver);
  sp->GetFragmentCustomUniforms()->RemoveAllUniforms();
  sp->GetVertexCustomUniforms()->RemoveAllUniforms();
  sp->RemoveAllSlangSpecializations();

  sp->SetSlangSpecialization("INormalModifier", "Flip");
  Pixel p = Grab(renWin, pixels);
  if (p.R + p.G + p.B > (original.R + original.G + original.B) / 3)
  {
    return Fail("INormalModifier did not turn the lit side away", p);
  }
  sp->RemoveAllSlangSpecializations();

  sp->SetSlangSpecialization("ISurfaceOutput", "RightHalfCut");
  Grab(renWin, pixels);
  const Pixel left = At(pixels, Size / 2 - 7, Size / 2);
  const Pixel right = At(pixels, Size / 2 + 7, Size / 2);
  if (!Near(right, background) || Near(left, background))
  {
    return Fail("ISurfaceOutput::keep did not discard the right half", right);
  }
  sp->SetSlangSpecialization("ISurfaceOutput", "Farthest");
  if (!Near(Grab(renWin, pixels), background))
  {
    return Fail(
      "ISurfaceOutput::depth did not push the sphere behind the plane", At(pixels, 100, 100));
  }
  sp->RemoveAllSlangSpecializations();
  sp->SetSlangModule(nullptr);

  const std::string hooksFile =
    (std::filesystem::temp_directory_path() / "TestSlangSurfaceShadingCustomization.slang")
      .string();
  {
    std::ofstream out(hooksFile);
    out << Hooks;
  }
  if (!sp->LoadSlangModule(hooksFile.c_str()))
  {
    return Fail("LoadSlangModule could not read the hooks", original);
  }
  std::filesystem::remove(hooksFile);

  const float blue[3] = { 0.f, 0.f, 1.f };
  const float red[3] = { 1.f, 0.f, 0.f };
  sp->SetSlangSpecialization("IShaderHooks", "Paint");
  sp->GetFragmentCustomUniforms()->SetUniform3f("hooks.tint", blue);
  if (!Dominant(p = Grab(renWin, pixels), 2))
  {
    return Fail("IShaderHooks::color() with a parameter was not applied (expected blue)", p);
  }
  sp->GetFragmentCustomUniforms()->SetUniform3f("hooks.tint", red);
  if (!Dominant(p = Grab(renWin, pixels), 0))
  {
    return Fail("a hook parameter value update was not applied (expected red)", p);
  }
  sp->GetFragmentCustomUniforms()->RemoveAllUniforms();

  sp->SetSlangSpecialization("IShaderHooks", "Shove");
  sp->GetVertexCustomUniforms()->SetUniformf("hooks.shiftX", 10.f);
  if (!Near(Grab(renWin, pixels), background))
  {
    return Fail("IShaderHooks::vertex() with a vertex custom uniform did not move the sphere",
      At(pixels, 100, 100));
  }
  sp->GetVertexCustomUniforms()->RemoveAllUniforms();

  sp->SetSlangSpecialization("IShaderHooks", "ShoveClip");
  if (!Near(Grab(renWin, pixels), background))
  {
    return Fail("IShaderHooks::position() did not move the sphere", At(pixels, 100, 100));
  }

  sp->SetSlangSpecialization("IShaderHooks", "HalfClip");
  Grab(renWin, pixels);
  if (!Near(At(pixels, Size / 2 + 7, Size / 2), background) ||
    Near(At(pixels, Size / 2 - 7, Size / 2), background))
  {
    return Fail(
      "IShaderHooks::clip() did not discard the right half", At(pixels, Size / 2 + 7, Size / 2));
  }

  sp->SetSlangSpecialization("IShaderHooks", "Far");
  if (!Near(Grab(renWin, pixels), background))
  {
    return Fail(
      "IShaderHooks::output() did not push the sphere behind the plane", At(pixels, 100, 100));
  }
  sp->RemoveAllSlangSpecializations();
  sp->SetSlangModule(nullptr);

  vtkNew<vtkTest::ErrorObserver> observer;
  sp->AddObserver(vtkCommand::WarningEvent, observer);
  mapper->AddObserver(vtkCommand::WarningEvent, observer);
  sp->AddFragmentShaderReplacement(
    "//VTK::Color::Impl", true, "diffuseColor = float3(0.f);", false);
  if (!observer->GetWarning() || !Near(p = Grab(renWin, pixels), original, 1))
  {
    return Fail("a string replacement was not reported, or changed the image", p);
  }
  observer->Clear();
  sp->SetFragmentShaderCode("// anything");
  if (!Near(p = Grab(renWin, pixels), original, 1) || !observer->GetWarning() ||
    observer->GetWarningMessage().find("fragment shader code") == std::string::npos)
  {
    return Fail("shader code was not reported, or changed the image", p);
  }
  sp->SetFragmentShaderCode(nullptr);

  if (!Near(p = Grab(renWin, pixels), original, 1))
  {
    return Fail("clearing every customization did not restore the template", p);
  }
  return EXIT_SUCCESS;
}
