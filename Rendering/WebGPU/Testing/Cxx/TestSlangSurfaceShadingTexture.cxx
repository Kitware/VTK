// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "vtkActor.h"
#include "vtkActor2D.h"
#include "vtkCommand.h"
#include "vtkImageData.h"
#include "vtkNew.h"
#include "vtkPolyDataMapper.h"
#include "vtkPolyDataMapper2D.h"
#include "vtkProperty.h"
#include "vtkProperty2D.h"
#include "vtkRegularPolygonSource.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkSlangShaderManager.h"
#include "vtkSmartPointer.h"
#include "vtkTestErrorObserver.h"
#include "vtkTesting.h"
#include "vtkTexture.h"
#include "vtkTexturedSphereSource.h"
#include "vtkUniforms.h"
#include "vtkUnsignedCharArray.h"
#include "vtkWebGPURenderWindow.h"
#include "vtkWebGPUShaderProperty.h"

#include <algorithm>
#include <cstdlib>
#include <iostream>

namespace
{
constexpr int Size = 200;

const char* RampModule = R"(
module ramp_materials;
import slangkit_shading;
public struct Ramp : IMaterial {
  float4 tint;
  Texture2D ramp;
  SamplerState rampSampler;
  public MaterialSample evaluate(SurfaceSample s) {
    MaterialSample m = HostDrivenMaterial().evaluate(s);
    m.baseColor = ramp.Sample(rampSampler, s.uv).rgb * tint.rgb;
    m.ambientColor = float3(0.f);
    m.specularColor = float3(0.f);
    return m;
  }
};
public struct Flat : IMaterial {
  public MaterialSample evaluate(SurfaceSample s) {
    MaterialSample m = HostDrivenMaterial().evaluate(s);
    m.baseColor = float3(0.f, 1.f, 0.f);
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

double ChannelFraction(vtkUnsignedCharArray* pixels, int channel)
{
  const vtkIdType n = pixels->GetNumberOfTuples();
  const int comps = pixels->GetNumberOfComponents();
  vtkIdType count = 0;
  for (vtkIdType i = 0; i < n; ++i)
  {
    const int c = pixels->GetValue(i * comps + channel);
    const int a = pixels->GetValue(i * comps + (channel + 1) % 3);
    const int b = pixels->GetValue(i * comps + (channel + 2) % 3);
    count += (c > 40 && c > 2 * a && c > 2 * b) ? 1 : 0;
  }
  return static_cast<double>(count) / static_cast<double>(n);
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
}

int TestSlangSurfaceShadingTexture(int, char*[])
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

  vtkNew<vtkTexturedSphereSource> sphere;
  sphere->SetThetaResolution(32);
  sphere->SetPhiResolution(24);
  vtkNew<vtkPolyDataMapper> mapper;
  mapper->SetInputConnection(sphere->GetOutputPort());
  vtkNew<vtkActor> actor;
  actor->SetMapper(mapper);
  actor->GetProperty()->SetColor(0.9, 0.9, 0.9);
  vtkNew<vtkRenderer> renderer;
  renderer->AddActor(actor);
  renderer->SetBackground(0.1, 0.1, 0.15);
  renWin->AddRenderer(renderer);

  auto makeTexture = [](int rows)
  {
    vtkNew<vtkImageData> image;
    image->SetDimensions(2, rows, 1);
    image->AllocateScalars(VTK_UNSIGNED_CHAR, 4);
    auto* texels = static_cast<unsigned char*>(image->GetScalarPointer());
    const unsigned char row[8] = { 255, 0, 0, 255, 0, 0, 255, 255 };
    for (int r = 0; r < rows; ++r)
    {
      std::copy(row, row + 8, texels + 8 * r);
    }
    vtkSmartPointer<vtkTexture> texture = vtkSmartPointer<vtkTexture>::New();
    texture->SetInputData(image);
    texture->InterpolateOff();
    return texture;
  };
  vtkSmartPointer<vtkTexture> texture = makeTexture(2);
  vtkSmartPointer<vtkTexture> texture1D = makeTexture(1);

  auto* shaderProperty = vtkWebGPUShaderProperty::SafeDownCast(actor->GetShaderProperty());
  if (!shaderProperty)
  {
    std::cerr << "Expected a vtkWebGPUShaderProperty.\n";
    return EXIT_FAILURE;
  }

  vtkNew<vtkUnsignedCharArray> templ, ramped, untextured;
  ::Grab(renWin, templ);

  shaderProperty->SetSlangModule(RampModule);
  shaderProperty->SetSlangSpecialization("IMaterial", "Ramp");
  const float white[4] = { 1.f, 1.f, 1.f, 1.f };
  shaderProperty->GetFragmentCustomUniforms()->SetUniform4f("material.tint", white);
  actor->GetProperty()->SetTexture("material.ramp", texture);
  ::Grab(renWin, ramped);
  const double red = ::ChannelFraction(ramped, 0);
  const double green = ::ChannelFraction(ramped, 1);
  const double blue = ::ChannelFraction(ramped, 2);
  if (red < 0.1 || blue < 0.1 || green > 0.001)
  {
    std::cerr << "Expected red and blue halves; got " << 100 * red << "% red, " << 100 * green
              << "% green, " << 100 * blue << "% blue pixels.\n";
    return EXIT_FAILURE;
  }

  vtkNew<vtkTest::ErrorObserver> actorObserver;
  actor->AddObserver(vtkCommand::WarningEvent, actorObserver);
  actor->GetProperty()->SetTexture("material.ramp", texture1D);
  shaderProperty->SetSlangTexture("material.ramp", texture);
  vtkNew<vtkUnsignedCharArray> named;
  ::Grab(renWin, named);
  const double namedDiff = ::DifferingFraction(ramped, named, 1);
  if (namedDiff > 0.001 || actorObserver->GetWarning())
  {
    std::cerr << "A texture named on the shader property does not take precedence over the "
                 "vtkProperty one ("
              << 100 * namedDiff << "% of pixels differ). " << actorObserver->GetWarningMessage()
              << "\n";
    return EXIT_FAILURE;
  }
  shaderProperty->SetSlangTexture("material.ramp", nullptr);
  struct Case
  {
    vtkTexture* Texture;
    const char* Expected;
  };
  for (const Case& c : { Case{ texture1D, "is 1D" }, Case{ nullptr, "not set" } })
  {
    actorObserver->Clear();
    actor->GetProperty()->RemoveTexture("material.ramp");
    if (c.Texture)
    {
      actor->GetProperty()->SetTexture("material.ramp", c.Texture);
    }
    ::Grab(renWin, untextured);
    if (!actorObserver->GetWarning() ||
      actorObserver->GetWarningMessage().find("'material.ramp' ") == std::string::npos ||
      actorObserver->GetWarningMessage().find(c.Expected) == std::string::npos)
    {
      std::cerr << "Expected a warning that 'material.ramp' " << c.Expected << "; got: '"
                << actorObserver->GetWarningMessage() << "'\n";
      return EXIT_FAILURE;
    }
    const double fallbackDiff = ::DifferingFraction(templ, untextured, 1);
    if (fallbackDiff > 0.001)
    {
      std::cerr << "With 'material.ramp' " << c.Expected
                << ", the override did not fall back to the template (" << 100 * fallbackDiff
                << "% of pixels differ).\n";
      return EXIT_FAILURE;
    }
  }

  // Selecting another type and changing the textures it needs in the same frame shade with that
  // type, without warning about the textures of the type it replaced.
  actor->GetProperty()->SetTexture("material.ramp", texture);
  ::Grab(renWin, untextured);
  actorObserver->Clear();
  shaderProperty->SetSlangSpecialization("IMaterial", "Flat");
  shaderProperty->GetFragmentCustomUniforms()->RemoveUniform("material.tint");
  actor->GetProperty()->RemoveTexture("material.ramp");
  vtkNew<vtkUnsignedCharArray> flat;
  ::Grab(renWin, flat);
  const double flatGreen = ::ChannelFraction(flat, 1);
  if (actorObserver->GetWarning() || flatGreen < 0.1)
  {
    std::cerr << "Selecting a type without textures while removing the texture did not shade "
                 "with that type ("
              << 100 * flatGreen << "% green pixels). " << actorObserver->GetWarningMessage()
              << "\n";
    return EXIT_FAILURE;
  }
  shaderProperty->SetSlangSpecialization("IMaterial", "Ramp");
  shaderProperty->GetFragmentCustomUniforms()->SetUniform4f("material.tint", white);
  actor->GetProperty()->SetTexture("material.ramp", texture);
  vtkNew<vtkUnsignedCharArray> rampedAgain;
  ::Grab(renWin, rampedAgain);
  const double rampedAgainDiff = ::DifferingFraction(ramped, rampedAgain, 1);
  if (actorObserver->GetWarning() || rampedAgainDiff > 0.001)
  {
    std::cerr << "Selecting a type with a texture while setting the texture did not shade with "
                 "that type ("
              << 100 * rampedAgainDiff << "% of pixels differ). "
              << actorObserver->GetWarningMessage() << "\n";
    return EXIT_FAILURE;
  }

  actor->GetProperty()->RemoveTexture("material.ramp");
  shaderProperty->RemoveAllSlangSpecializations();
  shaderProperty->GetFragmentCustomUniforms()->RemoveAllUniforms();
  shaderProperty->SetSlangModule(R"(
module ramp_hooks;
import slangkit_hooks;
public struct RampHooks : IShaderHooks {
  Texture2D ramp;
  SamplerState rampSampler;
  public override void color(inout FragmentContext f) {
    f.diffuseColor = ramp.Sample(rampSampler, f.uv).rgb;
    f.ambientColor = float3(0.f);
    f.specularColor = float3(0.f);
  }
};
public struct ClippedRampHooks : IShaderHooks {
  Texture2D ramp;
  SamplerState rampSampler;
  public override bool clip(inout FragmentContext f) { return f.positionVC.x < 0.f; }
  public override void color(inout FragmentContext f) {
    f.diffuseColor = ramp.Sample(rampSampler, f.uv).rgb;
    f.ambientColor = float3(0.f);
    f.specularColor = float3(0.f);
  }
};
)");
  shaderProperty->SetSlangSpecialization("IShaderHooks", "RampHooks");
  actor->GetProperty()->SetTexture("hooks.ramp", texture);
  vtkNew<vtkUnsignedCharArray> hooked;
  actorObserver->Clear();
  ::Grab(renWin, hooked);
  const double hookedDiff = ::DifferingFraction(ramped, hooked, 2);
  if (hookedDiff > 0.001 || actorObserver->GetWarning())
  {
    std::cerr << "A texture in a hook does not render like the IMaterial one (" << 100 * hookedDiff
              << "% of pixels differ). " << actorObserver->GetWarningMessage() << "\n";
    return EXIT_FAILURE;
  }

  shaderProperty->SetSlangSpecialization("IShaderHooks", "ClippedRampHooks");
  vtkNew<vtkUnsignedCharArray> clipped;
  ::Grab(renWin, clipped);
  const int comps = clipped->GetNumberOfComponents();
  int keptDiffer = 0, cutKept = 0;
  for (int y = 0; y < Size; ++y)
  {
    for (int x = 0; x < Size; ++x)
    {
      const vtkIdType i = (static_cast<vtkIdType>(y) * Size + x) * comps;
      bool same = true, background = true;
      for (int c = 0; c < 3; ++c)
      {
        same &= std::abs(clipped->GetValue(i + c) - hooked->GetValue(i + c)) <= 2;
        background &= std::abs(clipped->GetValue(i + c) - templ->GetValue(comps * 0 + c)) <= 2;
      }
      if (x < Size / 2 - 4)
      {
        keptDiffer += same ? 0 : 1;
      }
      else if (x > Size / 2 + 4)
      {
        cutKept += background ? 0 : 1;
      }
    }
  }
  if (keptDiffer > 0 || cutKept > 0)
  {
    std::cerr << "A clip() hook with a texture sampled in color() did not render: " << keptDiffer
              << " kept and " << cutKept << " clipped pixels are wrong.\n";
    return EXIT_FAILURE;
  }

  // Resizing a texture's image in place replaces the GPU texture that the actor has bound.
  shaderProperty->SetSlangSpecialization("IShaderHooks", "RampHooks");
  vtkImageData* image = texture->GetInput();
  image->SetDimensions(4, 2, 1);
  image->AllocateScalars(VTK_UNSIGNED_CHAR, 4);
  auto* texels = static_cast<unsigned char*>(image->GetScalarPointer());
  const unsigned char greenTexel[4] = { 0, 255, 0, 255 };
  for (int i = 0; i < 8; ++i)
  {
    std::copy(greenTexel, greenTexel + 4, texels + 4 * i);
  }
  image->Modified();
  vtkNew<vtkUnsignedCharArray> resized;
  actorObserver->Clear();
  ::Grab(renWin, resized);
  const double resizedGreen = ::ChannelFraction(resized, 1);
  if (resizedGreen < 0.1 || actorObserver->GetWarning())
  {
    std::cerr << "Resizing the image of a bound texture did not render its new contents ("
              << 100 * resizedGreen << "% green pixels). " << actorObserver->GetWarningMessage()
              << "\n";
    return EXIT_FAILURE;
  }

  // A property texture named after a field is bound to that field only. Without a type that
  // declares the field, it does not color the actor.
  shaderProperty->RemoveAllSlangSpecializations();
  vtkNew<vtkUnsignedCharArray> unselected;
  ::Grab(renWin, unselected);
  const double unselectedDiff = ::DifferingFraction(templ, unselected, 1);
  if (unselectedDiff > 0.001)
  {
    std::cerr << "The property texture 'hooks.ramp' colored the actor without a type that "
                 "declares it ("
              << 100 * unselectedDiff << "% of pixels differ from the template).\n";
    return EXIT_FAILURE;
  }

  renderer->RemoveActor(actor);
  vtkNew<vtkRegularPolygonSource> square;
  square->SetNumberOfSides(4);
  square->SetCenter(Size / 2, Size / 2, 0);
  square->SetRadius(40);
  vtkNew<vtkPolyDataMapper2D> mapper2D;
  mapper2D->SetInputConnection(square->GetOutputPort());
  vtkNew<vtkActor2D> actor2D;
  actor2D->SetMapper(mapper2D);
  actor2D->GetProperty()->SetColor(1, 0.5, 0);
  renderer->AddViewProp(actor2D);
  vtkNew<vtkTest::ErrorObserver> mapper2DObserver;
  mapper2D->AddObserver(vtkCommand::WarningEvent, mapper2DObserver);
  auto* property2D = vtkWebGPUShaderProperty::SafeDownCast(actor2D->GetShaderProperty());
  property2D->SetSlangModule(R"(
module ramp_2d;
import slangkit_hooks;
public struct Ramp2D : IShaderHooks {
  Texture2D ramp;
  SamplerState rampSampler;
  public override void color(inout FragmentContext f) {
    f.diffuseColor = ramp.Sample(rampSampler, float2(0.75f, 0.5f)).rgb;
  }
};
)");
  property2D->SetSlangSpecialization("IShaderHooks", "Ramp2D");
  // The image of `texture` was resized and filled with green above.
  property2D->SetSlangTexture("hooks.ramp", makeTexture(2));
  auto center = [&](vtkUnsignedCharArray* pixels, int c)
  {
    return static_cast<int>(
      pixels->GetValue((Size / 2 * Size + Size / 2) * pixels->GetNumberOfComponents() + c));
  };
  vtkNew<vtkUnsignedCharArray> square2D, fallback2D;
  ::Grab(renWin, square2D);
  if (center(square2D, 2) < 150 || center(square2D, 0) > 60 || mapper2DObserver->GetWarning())
  {
    std::cerr << "A 2D prop did not sample its named texture (center " << center(square2D, 0)
              << ", " << center(square2D, 1) << ", " << center(square2D, 2) << "). "
              << mapper2DObserver->GetWarningMessage() << "\n";
    return EXIT_FAILURE;
  }
  property2D->SetSlangTexture("hooks.ramp", nullptr);
  ::Grab(renWin, fallback2D);
  if (!mapper2DObserver->GetWarning() ||
    mapper2DObserver->GetWarningMessage().find("'hooks.ramp' is not set") == std::string::npos ||
    center(fallback2D, 0) < 200 || center(fallback2D, 2) > 60)
  {
    std::cerr << "A 2D prop without its texture did not warn and fall back to WGSL (center "
              << center(fallback2D, 0) << ", " << center(fallback2D, 1) << ", "
              << center(fallback2D, 2) << "). " << mapper2DObserver->GetWarningMessage() << "\n";
    return EXIT_FAILURE;
  }
  return EXIT_SUCCESS;
}
