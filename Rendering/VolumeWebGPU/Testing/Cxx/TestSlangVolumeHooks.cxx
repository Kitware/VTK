// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
// A volume's shader property selects an IVolumeShaderHooks type, and the ray caster calls it on
// its samples. Each hook is checked by what it does to the pixels, on the march of one volume and
// on the march of several.

#include "vtkWebGPUVolumeTestHelpers.h"

#include "vtkCamera.h"
#include "vtkContourValues.h"
#include "vtkGPUVolumeRayCastMapper.h"
#include "vtkImageData.h"
#include "vtkPointData.h"
#include "vtkRTAnalyticSource.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkSlangShaderManager.h"
#include "vtkTestErrorObserver.h"
#include "vtkTesting.h"
#include "vtkTexture.h"
#include "vtkUniforms.h"
#include "vtkUnsignedCharArray.h"
#include "vtkVolume.h"
#include "vtkVolumeProperty.h"
#include "vtkWebGPUShaderProperty.h"
#include "vtkWebGPUVolumeRayCastMapper.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <string>

namespace
{
constexpr int Size = 160;
constexpr int Half = 12;
const double Background[3] = { 0.1, 0.1, 0.15 };

const char* const Hooks = R"(
module test_volume_hooks;
import slangkit_volume;

public struct Probe : IVolumeShaderHooks
{
    float3 tint;
    float  cut;
    float  opacityScale;
    int    hidden;
    int    stage;

    public override bool clip(VolumeSample s)
    {
        return s.position.x < cut && int(s.volume) != hidden;
    }
    public override void opacity(inout VolumeSample s) { s.opacity *= opacityScale; }
    public override void color(inout VolumeSample s)
    {
        if (stage == 1)
            s.color = tint;
    }
    public override void lit(inout VolumeSample s)
    {
        if (stage == 2)
            s.color = tint;
    }
    public override void output(inout VolumeResult r)
    {
        if (stage == 3)
            r.color = float4(tint * r.color.a, r.color.a);
        if (stage == 4)
            r.color = float4(tint, 1.f);
    }
};

public struct Ramped : IVolumeShaderHooks
{
    Texture2D    ramp;
    SamplerState rampSampler;

    public override void color(inout VolumeSample s)
    {
        s.color = ramp.SampleLevel(rampSampler, float2(s.normalized, 0.5f), 0.f).rgb;
    }
};
)";

int Fail(const std::string& what)
{
  std::cerr << "FAILED: " << what << "\n";
  return EXIT_FAILURE;
}

vtkSmartPointer<vtkImageData> Wavelet()
{
  vtkNew<vtkRTAnalyticSource> source;
  source->SetWholeExtent(-Half, Half, -Half, Half, -Half, Half);
  source->Update();
  auto image = vtkSmartPointer<vtkImageData>::New();
  image->ShallowCopy(source->GetOutput());
  return image;
}

/// A volume of the size of the wavelet whose scalars are 250 at the greatest x, 200 in the cells
/// of least x, and 0 at one corner for the range of the transfer functions.
vtkSmartPointer<vtkImageData> Step()
{
  auto image = vtkSmartPointer<vtkImageData>::New();
  image->SetOrigin(-Half, -Half, -Half);
  image->SetDimensions(2 * Half + 1, 2 * Half + 1, 2 * Half + 1);
  image->AllocateScalars(VTK_FLOAT, 1);
  auto* scalars = static_cast<float*>(image->GetScalarPointer());
  for (int k = 0; k <= 2 * Half; ++k)
  {
    for (int j = 0; j <= 2 * Half; ++j)
    {
      for (int i = 0; i <= 2 * Half; ++i)
      {
        *scalars++ = i >= 14 ? 250.0f : 200.0f;
      }
    }
  }
  static_cast<float*>(image->GetScalarPointer())[0] = 0.0f;
  return image;
}

double DifferingFraction(const vtkWebGPUVolumeTest::Frame& a, const vtkWebGPUVolumeTest::Frame& b)
{
  if (a.Pixels.size() != b.Pixels.size() || a.Pixels.empty())
  {
    return 1.0;
  }
  std::size_t differing = 0;
  for (std::size_t i = 0; i + 2 < a.Pixels.size(); i += 3)
  {
    int largest = 0;
    for (int c = 0; c < 3; ++c)
    {
      largest = std::max(largest, std::abs(a.Pixels[i + c] - b.Pixels[i + c]));
    }
    differing += largest > 1 ? 1 : 0;
  }
  return static_cast<double>(differing) / static_cast<double>(a.Pixels.size() / 3);
}

/// Whether nothing in the frame is redder or bluer than the background, as when all that was
/// drawn over it is green.
bool OnlyGreen(const vtkWebGPUVolumeTest::Frame& frame)
{
  const int red = static_cast<int>(Background[0] * 255.0 + 0.5) + 2;
  const int blue = static_cast<int>(Background[2] * 255.0 + 0.5) + 2;
  for (std::size_t i = 0; i + 2 < frame.Pixels.size(); i += 3)
  {
    if (frame.Pixels[i] > red || frame.Pixels[i + 2] > blue)
    {
      return false;
    }
  }
  return true;
}

/// A window on one wavelet, or on two side by side, whose first volume has the shader property.
struct Scene
{
  vtkNew<vtkRenderWindow> Window;
  vtkNew<vtkRenderer> Renderer;
  vtkSmartPointer<vtkVolume> Volume;
  vtkGPUVolumeRayCastMapper* Mapper = nullptr;
  vtkWebGPUShaderProperty* Shader = nullptr;
  /// The shader property of the second volume, when there are two.
  vtkWebGPUShaderProperty* SecondShader = nullptr;
  /// What the first volume's mapper warned of and reported as errors.
  vtkNew<vtkTest::ErrorObserver> Messages;

  explicit Scene(vtkImageData* image, bool two = false)
  {
    this->Window->SetSize(Size, Size);
    this->Window->SetShowWindow(false);
    this->Window->SetUseOffScreenBuffers(true);
    this->Renderer->SetBackground(Background[0], Background[1], Background[2]);
    this->Window->AddRenderer(this->Renderer);
    double range[2];
    image->GetScalarRange(range);
    for (int i = 0; i < (two ? 2 : 1); ++i)
    {
      vtkNew<vtkGPUVolumeRayCastMapper> mapper;
      mapper->SetInputData(image);
      vtkNew<vtkVolume> volume;
      volume->SetMapper(mapper);
      volume->SetProperty(vtkWebGPUVolumeTest::MakeProperty(range));
      volume->SetPosition(i * 3.0 * Half, 0.0, 0.0);
      this->Renderer->AddVolume(volume);
      if (i == 0)
      {
        this->Volume = volume;
        this->Mapper = mapper;
        this->Shader = vtkWebGPUShaderProperty::SafeDownCast(volume->GetShaderProperty());
        mapper->AddObserver(vtkCommand::WarningEvent, this->Messages);
        mapper->AddObserver(vtkCommand::ErrorEvent, this->Messages);
      }
      else
      {
        this->SecondShader = vtkWebGPUShaderProperty::SafeDownCast(volume->GetShaderProperty());
      }
    }
    this->Renderer->ResetCamera();
    if (!two)
    {
      this->Renderer->GetActiveCamera()->Azimuth(30);
      this->Renderer->GetActiveCamera()->Elevation(20);
    }
    this->Renderer->ResetCameraClippingRange();
  }

  /// Select Probe with values that leave the volume as it is.
  void SelectProbe()
  {
    this->Shader->SetSlangModule(Hooks);
    this->Shader->SetSlangSpecialization("IVolumeShaderHooks", "Probe");
    const float green[3] = { 0.0f, 1.0f, 0.0f };
    this->Set("hooks.tint", green);
    this->Set("hooks.cut", 1.0e9f);
    this->Set("hooks.opacityScale", 1.0f);
    this->Set("hooks.hidden", -1);
    this->Set("hooks.stage", 0);
  }

  void Set(const char* name, float value)
  {
    this->Shader->GetFragmentCustomUniforms()->SetUniformf(name, value);
  }
  void Set(const char* name, int value)
  {
    this->Shader->GetFragmentCustomUniforms()->SetUniformi(name, value);
  }
  void Set(const char* name, const float value[3])
  {
    this->Shader->GetFragmentCustomUniforms()->SetUniform3f(name, value);
  }

  vtkWebGPUVolumeTest::Frame Draw()
  {
    this->Window->Render();
    this->Window->Render();
    return vtkWebGPUVolumeTest::Capture(this->Window);
  }
};

/// Pixels of the left or of the right half of the frame that are not background.
std::size_t LitIn(const vtkWebGPUVolumeTest::Frame& frame, bool right)
{
  std::size_t count = 0;
  for (int y = 0; y < frame.Height; ++y)
  {
    for (int x = right ? frame.Width / 2 : 0; x < (right ? frame.Width : frame.Width / 2); ++x)
    {
      const unsigned char* pixel = frame.At(x, y);
      bool lit = false;
      for (int c = 0; c < 3; ++c)
      {
        lit = lit || std::abs(pixel[c] - static_cast<int>(Background[c] * 255.0 + 0.5)) > 12;
      }
      count += lit ? 1 : 0;
    }
  }
  return count;
}
}

int TestSlangVolumeHooks(int, char*[])
{
  if (!vtkSlangShaderManager::IsSlangAvailable())
  {
    std::cout << "Slang is unavailable; skipping.\n";
    return VTK_SKIP_RETURN_CODE;
  }

  const auto wavelet = Wavelet();
  int result = EXIT_SUCCESS;
  const auto check = [&result](bool passed, const std::string& what)
  {
    std::cout << (passed ? "ok: " : "not ok: ") << what << "\n";
    if (!passed)
    {
      result = Fail(what);
    }
  };

  // The frame every hook is measured against: the Slang ray caster with its default types.
  vtkWebGPUVolumeTest::Frame plain;
  std::size_t plainLit = 0;
  {
    Scene scene(wavelet);
    if (!vtkWebGPUVolumeTest::CheckClass(scene.Mapper, "vtkWebGPUVolumeRayCastMapper") ||
      scene.Shader == nullptr)
    {
      return Fail("this test needs the WebGPU volume mapper and shader property");
    }
    scene.Shader->UseSlangOn();
    plain = scene.Draw();
    plainLit = plain.CountLit(Background);
    check(plainLit > 0, "the default types draw the volume");
  }

  // One volume, which SlangKit's marchVolume draws.
  {
    Scene scene(wavelet);
    scene.SelectProbe();
    const auto neutral = scene.Draw();
    check(DifferingFraction(plain, neutral) <= 0.001,
      "hooks that change nothing draw what the default types draw");

    scene.Set("hooks.cut", 0.0f);
    const std::size_t half = scene.Draw().CountLit(Background);
    check(half > plainLit / 5 && half < 4 * plainLit / 5,
      "clip() keeps the part of the volume it returns true for (" + std::to_string(half) + " of " +
        std::to_string(plainLit) + " pixels)");
    scene.Set("hooks.cut", -1.0e9f);
    check(scene.Draw().CountLit(Background) == 0, "clip() can hide every sample");
    scene.Mapper->SetBlendModeToMaximumIntensity();
    check(
      scene.Draw().CountLit(Background) == 0, "clip() hides samples of an intensity projection");
    scene.Mapper->SetBlendModeToComposite();
    scene.Set("hooks.cut", 1.0e9f);

    scene.Set("hooks.opacityScale", 0.0f);
    check(scene.Draw().CountLit(Background) == 0, "opacity() can make every sample transparent");
    scene.Set("hooks.opacityScale", 1.0f);

    scene.Set("hooks.stage", 1);
    const auto tinted = scene.Draw();
    check(tinted.CountLit(Background) > 0 && OnlyGreen(tinted), "color() replaces the color");

    // lit() runs after the lighting and color() before it, so only color()'s tint is lit.
    scene.Volume->GetProperty()->ShadeOn();
    const auto tintedThenLit = scene.Draw();
    scene.Set("hooks.stage", 2);
    const auto litThenTinted = scene.Draw();
    check(DifferingFraction(tinted, litThenTinted) <= 0.001,
      "lit() replaces the color after the lighting");
    check(DifferingFraction(tintedThenLit, litThenTinted) > 0.01,
      "color() changes the color before the lighting");
    scene.Volume->GetProperty()->ShadeOff();

    scene.Set("hooks.stage", 3);
    const auto recolored = scene.Draw();
    check(recolored.CountLit(Background) > 0 && OnlyGreen(recolored),
      "output() changes the color of the ray");
    scene.Set("hooks.stage", 4);
    scene.Set("hooks.opacityScale", 0.0f);
    check(scene.Draw().CountLit(Background) == 0,
      "output() is not called for a ray that shows nothing");
    scene.Set("hooks.opacityScale", 1.0f);

    scene.Set("hooks.stage", 1);
    scene.Mapper->SetBlendModeToIsoSurface();
    scene.Volume->GetProperty()->GetIsoSurfaceValues()->SetValue(0, 160.0);
    const auto surface = scene.Draw();
    check(surface.CountLit(Background) > 0 && OnlyGreen(surface),
      "color() replaces the color of an isosurface");
    scene.Mapper->SetBlendModeToComposite();

    // A field that is a texture.
    vtkNew<vtkImageData> ramp;
    ramp->SetDimensions(2, 2, 1);
    ramp->AllocateScalars(VTK_UNSIGNED_CHAR, 4);
    auto* texels = static_cast<unsigned char*>(ramp->GetScalarPointer());
    for (int i = 0; i < 4; ++i)
    {
      texels[4 * i + 0] = 0;
      texels[4 * i + 1] = 255;
      texels[4 * i + 2] = 0;
      texels[4 * i + 3] = 255;
    }
    vtkNew<vtkTexture> texture;
    texture->SetInputData(ramp);
    scene.Shader->SetSlangSpecialization("IVolumeShaderHooks", "Ramped");
    scene.Shader->GetFragmentCustomUniforms()->RemoveAllUniforms();
    scene.Shader->SetSlangTexture("hooks.ramp", texture);
    const auto ramped = scene.Draw();
    check(DifferingFraction(tinted, ramped) <= 0.001, "a hook reads a texture field");
    check(!scene.Messages->GetWarning() && !scene.Messages->GetError(),
      "the hooks compile and bind without a message: " + scene.Messages->GetWarningMessage() +
        scene.Messages->GetErrorMessage());

    // Without the texture the frame is drawn by the WGSL shaders, which a warning says.
    scene.Shader->RemoveAllSlangTextures();
    const auto unbound = scene.Draw();
    check(scene.Messages->GetWarningMessage().find("cannot be bound") != std::string::npos,
      "a texture field without a texture warns");
    check(DifferingFraction(plain, unbound) <= 0.001,
      "a texture field without a texture leaves the volume as the WGSL shaders draw it");
  }

  // An intensity projection steps over the cells that cannot hold a greater scalar than one its
  // ray is sure to reach. Here the cells that hold the greatest scalars are clipped away, and
  // what is left is only drawn if the projection did not count on them.
  {
    Scene scene(Step());
    scene.SelectProbe();
    auto* mapper = vtkWebGPUVolumeRayCastMapper::SafeDownCast(scene.Mapper);
    mapper->SetBlendModeToMaximumIntensity();
    scene.Set("hooks.cut", -0.4f * Half);
    const auto skipping = scene.Draw();
    mapper->EmptySpaceSkippingOff();
    const auto visiting = scene.Draw();
    check(visiting.CountLit(Background) > 0 && DifferingFraction(visiting, skipping) <= 0.001,
      "clip() keeps part of an intensity projection whatever the projection skips (" +
        std::to_string(skipping.CountLit(Background)) + " of " +
        std::to_string(visiting.CountLit(Background)) + " pixels)");
  }

  // Several volumes, which the ray caster's own march draws. The hook sees which is which.
  {
    Scene scene(wavelet, true);
    scene.SelectProbe();
    const auto both = scene.Draw();
    scene.Set("hooks.hidden", 0);
    const auto second = scene.Draw();
    scene.Set("hooks.hidden", 1);
    const auto first = scene.Draw();
    check(LitIn(both, false) > 0 && LitIn(both, true) > 0, "two volumes are drawn side by side");
    check(LitIn(second, false) == 0 && LitIn(second, true) > 0 && LitIn(first, false) > 0 &&
        LitIn(first, true) == 0,
      "clip() tells the volumes of a pass apart");
    scene.Set("hooks.hidden", -1);
    scene.Set("hooks.stage", 1);
    const auto tinted = scene.Draw();
    check(tinted.CountLit(Background) > 0 && OnlyGreen(tinted),
      "color() replaces the color of every volume of the pass");
    scene.Set("hooks.stage", 0);
    scene.Set("hooks.opacityScale", 0.0f);
    check(scene.Draw().CountLit(Background) == 0,
      "opacity() can make every sample of several volumes transparent");
    scene.Set("hooks.stage", 4);
    check(scene.Draw().CountLit(Background) == 0,
      "output() is not called for a ray through several volumes that shows nothing");

    // One program draws both volumes, so the second cannot have types of its own.
    scene.Set("hooks.opacityScale", 1.0f);
    scene.Set("hooks.stage", 1);
    check(!scene.Messages->GetWarning() && !scene.Messages->GetError(),
      "two volumes with one set of types draw without a message: " +
        scene.Messages->GetWarningMessage() + scene.Messages->GetErrorMessage());
    scene.SecondShader->SetSlangModule(Hooks);
    scene.SecondShader->SetSlangSpecialization("IVolumeShaderHooks", "Ramped");
    const auto conflicting = scene.Draw();
    check(
      scene.Messages->GetWarningMessage().find("select different Slang types") != std::string::npos,
      "volumes of a pass that select different types warn");
    check(!scene.Messages->GetError() && DifferingFraction(tinted, conflicting) <= 0.001,
      "the types of the first volume draw every volume of the pass");
  }

  // The fields hold the values of the first volume that selects the types. When that volume
  // leaves the pass, the next one's values take their place, even if they were set long before.
  {
    Scene scene(wavelet, true);
    scene.SecondShader->SetSlangModule(Hooks);
    scene.SecondShader->SetSlangSpecialization("IVolumeShaderHooks", "Probe");
    auto* secondValues = scene.SecondShader->GetFragmentCustomUniforms();
    const float green[3] = { 0.0f, 1.0f, 0.0f };
    secondValues->SetUniform3f("hooks.tint", green);
    secondValues->SetUniformf("hooks.cut", 1.0e9f);
    secondValues->SetUniformf("hooks.opacityScale", 1.0f);
    secondValues->SetUniformi("hooks.hidden", -1);
    secondValues->SetUniformi("hooks.stage", 1);
    scene.SelectProbe();
    const auto firstValues = scene.Draw();
    check(!scene.Messages->GetWarning() && !OnlyGreen(firstValues),
      "volumes that select the same types draw with the values of the first");
    scene.Volume->VisibilityOff();
    const auto secondAlone = scene.Draw();
    check(LitIn(secondAlone, true) > 0 && OnlyGreen(secondAlone),
      "the values of the next volume are uploaded when the first leaves the pass");
  }

  // A module that does not compile says why, and the default types draw the volume.
  {
    Scene scene(wavelet);
    scene.Shader->SetSlangModule("module broken; import slangkit_volume;\n"
                                 "public struct Broken : IVolumeShaderHooks {\n"
                                 "  public override void color(inout VolumeSample s) {"
                                 " s.color = undefinedTint; } };");
    scene.Shader->SetSlangSpecialization("IVolumeShaderHooks", "Broken");
    const auto drawn = scene.Draw();
    const std::string messages = scene.Messages->GetErrorMessage();
    check(messages.find("undefinedTint") != std::string::npos &&
        messages.find("default types") != std::string::npos,
      "a module that does not compile reports the error");
    check(DifferingFraction(plain, drawn) <= 0.001,
      "a module that does not compile leaves the volume as the default types draw it");
  }

  // The ray caster takes IVolumeShaderHooks only.
  {
    Scene scene(wavelet);
    scene.Shader->SetSlangSpecialization("IMaterial", "HostDrivenMaterial");
    const auto drawn = scene.Draw();
    check(scene.Messages->GetWarningMessage().find("Ignoring Slang specializations") !=
        std::string::npos,
      "a type for an interface the ray caster does not take warns");
    check(DifferingFraction(plain, drawn) <= 0.001,
      "a type for an interface the ray caster does not take changes nothing");
  }

  return result;
}
