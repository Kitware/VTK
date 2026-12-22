// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
// A volume's shader property selects an IVolumeShaderHooks type, and the ray caster calls it on
// its samples. Each hook is checked by what it does to the pixels, on the march of one volume and
// on the march of several.

#include "vtkWebGPUVolumeTestHelpers.h"

#include "vtkCamera.h"
#include "vtkColorTransferFunction.h"
#include "vtkContourValues.h"
#include "vtkDataArray.h"
#include "vtkGPUVolumeRayCastMapper.h"
#include "vtkImageData.h"
#include "vtkPiecewiseFunction.h"
#include "vtkPlane.h"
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
#include "vtkWebGPURenderTextureDeviceResource.h"
#include "vtkWebGPUShaderProperty.h"
#include "vtkWebGPUTexture.h"
#include "vtkWebGPUVolumeRayCastCoordinator.h"
#include "vtkWebGPUVolumeRayCastMapper.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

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
    float  slab;
    float  opacityScale;
    float  opacityFloor;
    int    hidden;
    int    hiddenComponent;
    int    stage;

    public override bool clip(VolumeSample s)
    {
        return s.position.x < cut && abs(s.position.z) > slab && int(s.volume) != hidden;
    }
    public override void opacity(inout VolumeSample s)
    {
        s.opacity *= int(s.component) == hiddenComponent ? 0.f : opacityScale;
        if (s.volume == 0u)
            s.opacity = max(s.opacity, opacityFloor);
    }
    public override void color(inout VolumeSample s)
    {
        if (stage == 1)
            s.color = tint;
    }
    public override void lit(inout VolumeSample s)
    {
        if (stage == 2)
            s.color = tint;
        if (stage == 5)
            s.color = dot(s.gradient, s.gradient) > 0.f ? tint : float3(1.f, 0.f, 0.f);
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

// Slang compiles this, and WGSL does not allow it: the march calls color() in a loop and in
// branches, where a texture cannot be sampled with derivatives.
public struct Derived : IVolumeShaderHooks
{
    Texture2D    ramp;
    SamplerState rampSampler;

    public override void color(inout VolumeSample s)
    {
        s.color = ramp.Sample(rampSampler, float2(s.normalized, 0.5f)).rgb;
    }
};

// Whether WebGPU takes the pipeline of this one depends on what is bound: a texture that cannot
// be filtered is not sampled with a sampler that filters.
public struct Crossed : IVolumeShaderHooks
{
    Texture2D    ramp;
    SamplerState rampSampler;
    Texture2D    other;

    public override void color(inout VolumeSample s)
    {
        s.color = other.SampleLevel(rampSampler, float2(0.5f, 0.5f), 0.f).rgb +
            0.f * ramp.SampleLevel(rampSampler, float2(0.5f, 0.5f), 0.f).rgb;
    }
};

// Slang compiles this too, and its shader module is valid. The texture a property gives the
// field holds floats, so the pipeline is what WebGPU turns down.
public struct Counted : IVolumeShaderHooks
{
    Texture2D<uint4> counts;

    public override void color(inout VolumeSample s)
    {
        s.color = float3(counts.Load(int3(0, 0, 0)).rgb) / 255.f;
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

/// The wavelet in two components, the second running from its greatest scalar to its least.
vtkSmartPointer<vtkImageData> TwoComponents(vtkImageData* wavelet)
{
  double range[2];
  wavelet->GetScalarRange(range);
  vtkDataArray* scalars = wavelet->GetPointData()->GetScalars();
  auto image = vtkSmartPointer<vtkImageData>::New();
  image->SetExtent(wavelet->GetExtent());
  image->AllocateScalars(VTK_FLOAT, 2);
  auto* values = static_cast<float*>(image->GetScalarPointer());
  for (vtkIdType i = 0; i < scalars->GetNumberOfTuples(); ++i)
  {
    const double value = scalars->GetComponent(i, 0);
    values[2 * i] = static_cast<float>(value);
    values[2 * i + 1] = static_cast<float>(range[0] + range[1] - value);
  }
  return image;
}

/// A texture of one color.
vtkSmartPointer<vtkTexture> Flat(unsigned char red, unsigned char green, unsigned char blue)
{
  vtkNew<vtkImageData> image;
  image->SetDimensions(2, 2, 1);
  image->AllocateScalars(VTK_UNSIGNED_CHAR, 4);
  auto* texels = static_cast<unsigned char*>(image->GetScalarPointer());
  for (int i = 0; i < 4; ++i)
  {
    texels[4 * i + 0] = red;
    texels[4 * i + 1] = green;
    texels[4 * i + 2] = blue;
    texels[4 * i + 3] = 255;
  }
  auto texture = vtkSmartPointer<vtkTexture>::New();
  texture->SetInputData(image);
  return texture;
}

/// A volume of the size of the wavelet whose scalar is its z coordinate, so that the isosurface
/// of zero is the plane through its middle.
vtkSmartPointer<vtkImageData> Ramp()
{
  auto image = vtkSmartPointer<vtkImageData>::New();
  image->SetOrigin(-Half, -Half, -Half);
  image->SetDimensions(2 * Half + 1, 2 * Half + 1, 2 * Half + 1);
  image->AllocateScalars(VTK_FLOAT, 1);
  auto* scalars = static_cast<float*>(image->GetScalarPointer());
  for (int k = 0; k <= 2 * Half; ++k)
  {
    std::fill_n(scalars + k * (2 * Half + 1) * (2 * Half + 1), (2 * Half + 1) * (2 * Half + 1),
      static_cast<float>(k - Half));
  }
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

/// Select Probe with values that leave the volume as it is.
void SelectProbe(vtkWebGPUShaderProperty* shader)
{
  shader->SetSlangModule(Hooks);
  shader->SetSlangSpecialization("IVolumeShaderHooks", "Probe");
  vtkUniforms* values = shader->GetFragmentCustomUniforms();
  const float green[3] = { 0.0f, 1.0f, 0.0f };
  values->SetUniform3f("hooks.tint", green);
  values->SetUniformf("hooks.cut", 1.0e9f);
  values->SetUniformf("hooks.slab", -1.0f);
  values->SetUniformf("hooks.opacityScale", 1.0f);
  values->SetUniformf("hooks.opacityFloor", 0.0f);
  values->SetUniformi("hooks.hidden", -1);
  values->SetUniformi("hooks.hiddenComponent", -1);
  values->SetUniformi("hooks.stage", 0);
}

/// Whether the color image that a mapper rendered holds green where it holds anything, and holds
/// something.
bool OnlyGreenImage(vtkImageData* image)
{
  vtkDataArray* values = image->GetPointData()->GetScalars();
  if (values == nullptr || values->GetNumberOfComponents() < 3)
  {
    return false;
  }
  bool any = false;
  for (vtkIdType i = 0; i < values->GetNumberOfTuples(); ++i)
  {
    if (values->GetComponent(i, 0) > 2.0 || values->GetComponent(i, 2) > 2.0)
    {
      return false;
    }
    any = any || values->GetComponent(i, 1) > 12.0;
  }
  return any;
}

/// A window on one volume, or on two side by side, whose first volume has the shader property.
struct Scene
{
  vtkNew<vtkRenderWindow> Window;
  vtkNew<vtkRenderer> Renderer;
  vtkSmartPointer<vtkVolume> Volume;
  vtkGPUVolumeRayCastMapper* Mapper = nullptr;
  vtkWebGPUShaderProperty* Shader = nullptr;
  /// The second volume, when there are two.
  vtkSmartPointer<vtkVolume> SecondVolume;
  vtkGPUVolumeRayCastMapper* SecondMapper = nullptr;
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
        this->SecondVolume = volume;
        this->SecondMapper = mapper;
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

  /// Select Probe for the first volume.
  void SelectProbe() { ::SelectProbe(this->Shader); }

  /// The mappers and the properties of the volumes drawn.
  std::vector<vtkGPUVolumeRayCastMapper*> Mappers() const
  {
    return this->SecondMapper
      ? std::vector<vtkGPUVolumeRayCastMapper*>{ this->Mapper, this->SecondMapper }
      : std::vector<vtkGPUVolumeRayCastMapper*>{ this->Mapper };
  }
  std::vector<vtkVolumeProperty*> Properties() const
  {
    return this->SecondVolume ? std::vector<vtkVolumeProperty*>{ this->Volume->GetProperty(),
      this->SecondVolume->GetProperty() }
                              : std::vector<vtkVolumeProperty*>{ this->Volume->GetProperty() };
  }

  void Set(const char* name, float value)
  {
    this->Shader->GetFragmentCustomUniforms()->SetUniformf(name, value);
  }
  void Set(const char* name, int value)
  {
    this->Shader->GetFragmentCustomUniforms()->SetUniformi(name, value);
  }

  vtkWebGPUVolumeTest::Frame Draw()
  {
    this->Window->Render();
    this->Window->Render();
    return vtkWebGPUVolumeTest::Capture(this->Window);
  }

  /// The first frame after a change to a scene that was drawn before. What covers for types
  /// that fail does so in the frame that finds them failing, not in the one after.
  vtkWebGPUVolumeTest::Frame DrawOnce()
  {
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

int TestSlangVolumeHooks(int argc, char* argv[])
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
    scene.Set("hooks.stage", 5);
    check(DifferingFraction(tinted, scene.Draw()) <= 0.001, "a lit sample carries its gradient");
    scene.Volume->GetProperty()->ShadeOff();
    const auto flat = scene.Draw();
    check(flat.CountLit(Background) > 0 && !OnlyGreen(flat),
      "a sample that needed no gradient carries none");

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
    // Lit by the gradient of the opacity, an isosurface computes none of the scalar.
    scene.Volume->GetProperty()->ShadeOn();
    scene.Mapper->SetComputeNormalFromOpacity(true);
    scene.Set("hooks.stage", 5);
    const auto opacityLit = scene.Draw();
    check(opacityLit.CountLit(Background) > 0 && !OnlyGreen(opacityLit),
      "an isosurface lit by the gradient of the opacity carries no gradient of the scalar");
    scene.Mapper->SetComputeNormalFromOpacity(false);
    scene.Volume->GetProperty()->ShadeOff();
    scene.Set("hooks.stage", 1);
    scene.Mapper->SetBlendModeToComposite();

    // The image that the mapper renders instead of drawing is another program of the same types.
    scene.Mapper->RenderToImageOn();
    scene.Draw();
    vtkNew<vtkImageData> image;
    scene.Mapper->GetColorImage(image);
    check(OnlyGreenImage(image), "color() replaces the color of the image a mapper renders");
    scene.Mapper->RenderToImageOff();

    // Without a type the default ones draw the volume again.
    scene.Shader->RemoveAllSlangSpecializations();
    check(DifferingFraction(plain, scene.Draw()) <= 0.001,
      "a property whose types are removed draws what the default types draw");

    // A field that is a texture.
    scene.Shader->SetSlangSpecialization("IVolumeShaderHooks", "Ramped");
    scene.Shader->GetFragmentCustomUniforms()->RemoveAllUniforms();
    scene.Shader->SetSlangTexture("hooks.ramp", Flat(0, 255, 0));
    const auto ramped = scene.Draw();
    check(DifferingFraction(tinted, ramped) <= 0.001, "a hook reads a texture field");
    scene.Shader->SetSlangTexture("hooks.ramp", Flat(0, 0, 255));
    const auto blue = scene.Draw();
    check(
      blue.CountLit(Background) > 0 && !OnlyGreen(blue) && DifferingFraction(ramped, blue) > 0.01,
      "a hook reads the texture that replaces the one of a field");
    check(!scene.Messages->GetWarning() && !scene.Messages->GetError(),
      "the hooks compile and bind without a message: " + scene.Messages->GetWarningMessage() +
        scene.Messages->GetErrorMessage());

    // A texture that is not of the kind its field declares is one WebGPU does not bind: the
    // default types draw the volume, until the property has a texture that it does bind.
    vtkNew<vtkImageData> face;
    face->SetDimensions(2, 2, 1);
    face->AllocateScalars(VTK_UNSIGNED_CHAR, 4);
    face->GetPointData()->GetScalars()->Fill(255.0);
    vtkNew<vtkTexture> cube;
    cube->CubeMapOn();
    for (int i = 0; i < 6; ++i)
    {
      cube->SetInputDataObject(i, face);
    }
    scene.Shader->SetSlangTexture("hooks.ramp", cube);
    const auto unbindable = scene.DrawOnce();
    check(scene.Messages->GetErrorMessage().find("WebGPU does not take what is bound") !=
          std::string::npos &&
        DifferingFraction(plain, unbindable) <= 0.001,
      "a texture that WebGPU does not bind to its field reports it and the default types draw "
      "the volume: " +
        scene.Messages->GetErrorMessage());
    // What one device does not bind another one may, so the bind group is tried again once the
    // resources of the device are released, with nothing of the property changed.
    scene.Messages->Clear();
    vtkWebGPUVolumeRayCastCoordinator::GetForRenderer(scene.Renderer)
      ->ReleaseGraphicsResources(nullptr);
    const auto released = scene.DrawOnce();
    check(scene.Messages->GetErrorMessage().find("WebGPU does not take what is bound") !=
          std::string::npos &&
        DifferingFraction(plain, released) <= 0.001,
      "the texture is tried again once the device resources are released: " +
        scene.Messages->GetErrorMessage());
    scene.Messages->Clear();
    scene.Shader->SetSlangTexture("hooks.ramp", Flat(0, 255, 0));
    check(DifferingFraction(ramped, scene.DrawOnce()) <= 0.001 && !scene.Messages->GetError(),
      "the types are used again once the texture is one WebGPU binds");

    // So are they when the texture stays and its image becomes one that WebGPU binds: integers
    // are not bound to a field of floats, and only the image is modified when it is given bytes.
    vtkNew<vtkImageData> texels;
    texels->SetDimensions(2, 2, 1);
    texels->AllocateScalars(VTK_UNSIGNED_SHORT, 4);
    texels->GetPointData()->GetScalars()->Fill(65535.0);
    vtkNew<vtkTexture> integers;
    integers->SetColorModeToDirectScalars();
    integers->SetInputData(texels);
    scene.Shader->SetSlangTexture("hooks.ramp", integers);
    const auto integral = scene.DrawOnce();
    check(scene.Messages->GetErrorMessage().find("WebGPU does not take what is bound") !=
          std::string::npos &&
        DifferingFraction(plain, integral) <= 0.001,
      "a texture of integers is not bound to a field of floats and the default types draw the "
      "volume: " +
        scene.Messages->GetErrorMessage());
    scene.Messages->Clear();
    texels->AllocateScalars(VTK_UNSIGNED_CHAR, 4);
    for (vtkIdType i = 0; i < texels->GetNumberOfPoints(); ++i)
    {
      texels->GetPointData()->GetScalars()->SetTuple4(i, 0.0, 255.0, 0.0, 255.0);
    }
    texels->Modified();
    check(DifferingFraction(ramped, scene.DrawOnce()) <= 0.001 && !scene.Messages->GetError(),
      "the types are used again once the image of the texture is one WebGPU binds: " +
        scene.Messages->GetErrorMessage());

    // Without the texture the frame is drawn by the WGSL shaders, which a warning says.
    scene.Shader->RemoveAllSlangTextures();
    const auto unbound = scene.DrawOnce();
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

  // A slice, a two dimensional transfer function, a label map and several components are drawn
  // by the ray caster's own march, even of one volume.
  {
    Scene scene(wavelet);
    scene.SelectProbe();
    scene.Set("hooks.stage", 1);
    scene.Mapper->SetBlendModeToSlice();
    vtkNew<vtkPlane> plane;
    plane->SetOrigin(0, 0, 0);
    plane->SetNormal(1, 1, 0.5);
    scene.Volume->GetProperty()->SetSliceFunction(plane);
    const auto slice = scene.Draw();
    const std::size_t sliceLit = slice.CountLit(Background);
    check(sliceLit > 0 && OnlyGreen(slice), "color() replaces the color of a slice");
    scene.Set("hooks.cut", 0.0f);
    const std::size_t half = scene.Draw().CountLit(Background);
    check(half > 0 && half < sliceLit,
      "clip() keeps the part of a slice it returns true for (" + std::to_string(half) + " of " +
        std::to_string(sliceLit) + " pixels)");
    scene.Set("hooks.cut", 1.0e9f);
    scene.Set("hooks.stage", 3);
    const auto recolored = scene.Draw();
    check(recolored.CountLit(Background) > 0 && OnlyGreen(recolored),
      "output() changes the color of a slice");
  }
  {
    Scene scene(wavelet);
    scene.SelectProbe();
    vtkNew<vtkImageData> table;
    table->SetDimensions(32, 8, 1);
    table->AllocateScalars(VTK_FLOAT, 4);
    auto* entries = static_cast<float*>(table->GetScalarPointer());
    for (int j = 0; j < 8; ++j)
    {
      for (int i = 0; i < 32; ++i)
      {
        const float rgba[4] = { 1.0f, 0.0f, 1.0f, 0.4f * i / 31.0f };
        std::copy(rgba, rgba + 4, entries + 4 * (j * 32 + i));
      }
    }
    scene.Volume->GetProperty()->SetTransferFunctionMode(vtkVolumeProperty::TF_2D);
    scene.Volume->GetProperty()->SetTransferFunction2D(table);
    const auto magenta = scene.Draw();
    scene.Set("hooks.stage", 1);
    const auto tinted = scene.Draw();
    check(magenta.CountLit(Background) > 0 && !OnlyGreen(magenta) &&
        tinted.CountLit(Background) > 0 && OnlyGreen(tinted),
      "color() replaces the color of a two dimensional transfer function");
    scene.Set("hooks.opacityScale", 0.0f);
    check(scene.Draw().CountLit(Background) == 0,
      "opacity() scales the opacity of a two dimensional transfer function");
  }
  {
    Scene scene(wavelet);
    scene.SelectProbe();
    double range[2];
    wavelet->GetScalarRange(range);
    vtkNew<vtkImageData> labels;
    labels->SetExtent(wavelet->GetExtent());
    labels->AllocateScalars(VTK_UNSIGNED_CHAR, 1);
    labels->GetPointData()->GetScalars()->Fill(1.0);
    scene.Mapper->SetMaskInput(labels);
    scene.Mapper->SetMaskTypeToLabelMap();
    scene.Mapper->SetMaskBlendFactor(0.8f);
    vtkNew<vtkColorTransferFunction> red;
    red->AddRGBPoint(range[0], 0.0, 0.0, 0.0);
    red->AddRGBPoint(range[1], 1.0, 0.0, 0.0);
    vtkNew<vtkPiecewiseFunction> ramp;
    ramp->AddPoint(range[0], 0.0);
    ramp->AddPoint(range[1], 0.5);
    scene.Volume->GetProperty()->SetLabelColor(1, red);
    scene.Volume->GetProperty()->SetLabelScalarOpacity(1, ramp);
    const auto labelled = scene.Draw();
    scene.Set("hooks.stage", 1);
    const auto tinted = scene.Draw();
    check(labelled.CountLit(Background) > 0 && !OnlyGreen(labelled) &&
        tinted.CountLit(Background) > 0 && OnlyGreen(tinted),
      "color() replaces the color of a labelled sample");
  }
  {
    Scene scene(TwoComponents(wavelet));
    scene.SelectProbe();
    double range[2];
    wavelet->GetScalarRange(range);
    vtkNew<vtkColorTransferFunction> red;
    red->AddRGBPoint(range[0], 0.0, 0.0, 0.0);
    red->AddRGBPoint(range[1], 1.0, 0.0, 0.0);
    vtkNew<vtkPiecewiseFunction> ramp;
    ramp->AddPoint(range[0], 0.0);
    ramp->AddPoint(range[1], 0.5);
    vtkVolumeProperty* property = scene.Volume->GetProperty();
    property->IndependentComponentsOn();
    property->SetColor(1, red);
    property->SetScalarOpacity(1, ramp);
    const auto both = scene.Draw();
    scene.Set("hooks.hiddenComponent", 0);
    const auto second = scene.Draw();
    scene.Set("hooks.hiddenComponent", 1);
    const auto first = scene.Draw();
    check(first.CountLit(Background) > 0 && second.CountLit(Background) > 0 &&
        DifferingFraction(both, first) > 0.01 && DifferingFraction(both, second) > 0.01 &&
        DifferingFraction(first, second) > 0.01,
      "opacity() tells the components of a volume apart");
    scene.Set("hooks.hiddenComponent", -1);
    scene.Set("hooks.stage", 1);
    const auto tinted = scene.Draw();
    check(tinted.CountLit(Background) > 0 && OnlyGreen(tinted),
      "color() replaces the color that the components of a volume blend into");
    scene.Set("hooks.opacityScale", 0.0f);
    check(scene.Draw().CountLit(Background) == 0,
      "opacity() can make every component of a sample transparent");
  }

  // An isosurface is found between two samples. When clip() rejects the samples around it, the
  // ones kept on either side do not make one: in SlangKit's march of one volume and in the ray
  // caster's own of two.
  for (const bool two : { false, true })
  {
    Scene scene(Ramp(), two);
    scene.SelectProbe();
    vtkNew<vtkPiecewiseFunction> opaque;
    opaque->AddPoint(-Half, 1.0);
    opaque->AddPoint(Half, 1.0);
    for (vtkVolumeProperty* property : scene.Properties())
    {
      property->SetScalarOpacity(opaque);
      property->GetIsoSurfaceValues()->SetValue(0, 0.0);
    }
    for (vtkGPUVolumeRayCastMapper* mapper : scene.Mappers())
    {
      mapper->SetBlendModeToIsoSurface();
    }
    const std::size_t whole = scene.Draw().CountLit(Background);
    scene.Set("hooks.slab", 4.0f);
    const std::size_t clipped = scene.Draw().CountLit(Background);
    check(whole > 0 && clipped == 0,
      std::string("clip() hides the isosurface of ") + (two ? "several volumes" : "a volume") +
        " whose samples it rejects (" + std::to_string(clipped) + " of " + std::to_string(whole) +
        " pixels)");
  }

  // The transfer functions empty the cells that empty space skipping leaves out, and no hook
  // sees those. That holds too where another volume keeps the ray from skipping: here one that
  // is opaque everywhere and that clip() hides.
  {
    auto split = vtkSmartPointer<vtkImageData>::New();
    split->SetOrigin(-Half, -Half, -Half);
    split->SetDimensions(2 * Half + 1, 2 * Half + 1, 2 * Half + 1);
    split->AllocateScalars(VTK_FLOAT, 1);
    auto* scalars = static_cast<float*>(split->GetScalarPointer());
    for (vtkIdType i = 0; i < split->GetNumberOfPoints(); ++i)
    {
      scalars[i] = i % (2 * Half + 1) < 16 ? 0.0f : 200.0f;
    }
    Scene scene(split, true);
    scene.SelectProbe();
    vtkNew<vtkPiecewiseFunction> opaque;
    opaque->AddPoint(0.0, 0.5);
    opaque->AddPoint(200.0, 0.5);
    scene.SecondVolume->GetProperty()->SetScalarOpacity(opaque);
    scene.SecondVolume->SetPosition(0.0, 0.0, 0.0);
    scene.Set("hooks.opacityFloor", 0.3f);
    scene.Set("hooks.hidden", 1);
    const auto overlapped = scene.Draw();
    scene.SecondVolume->VisibilityOff();
    const auto alone = scene.Draw();
    check(alone.CountLit(Background) > 0 && DifferingFraction(alone, overlapped) <= 0.001,
      "opacity() sees the cells of a volume that another one overlaps as it does without it (" +
        std::to_string(overlapped.CountLit(Background)) + " and " +
        std::to_string(alone.CountLit(Background)) + " pixels)");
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

    for (vtkVolumeProperty* property : scene.Properties())
    {
      property->ShadeOn();
    }
    const auto tintedThenLit = scene.Draw();
    scene.Set("hooks.stage", 2);
    const auto litThenTinted = scene.Draw();
    check(DifferingFraction(tinted, litThenTinted) <= 0.001 &&
        DifferingFraction(tintedThenLit, litThenTinted) > 0.01,
      "lit() replaces the color of several volumes after the lighting, and color() before it");
    scene.Set("hooks.stage", 5);
    check(DifferingFraction(tinted, scene.Draw()) <= 0.001,
      "a lit sample of several volumes carries its gradient");
    for (vtkVolumeProperty* property : scene.Properties())
    {
      property->ShadeOff();
    }
    scene.Set("hooks.stage", 3);
    const auto recolored = scene.Draw();
    check(LitIn(recolored, false) > 0 && LitIn(recolored, true) > 0 && OnlyGreen(recolored),
      "output() changes the color of a ray through several volumes");

    scene.Set("hooks.stage", 1);
    for (vtkGPUVolumeRayCastMapper* mapper : scene.Mappers())
    {
      mapper->SetBlendModeToIsoSurface();
    }
    for (vtkVolumeProperty* property : scene.Properties())
    {
      property->GetIsoSurfaceValues()->SetValue(0, 160.0);
    }
    const auto surfaces = scene.Draw();
    check(LitIn(surfaces, false) > 0 && LitIn(surfaces, true) > 0 && OnlyGreen(surfaces),
      "color() replaces the color of the isosurfaces of several volumes");
    for (vtkVolumeProperty* property : scene.Properties())
    {
      property->ShadeOn();
    }
    for (vtkGPUVolumeRayCastMapper* mapper : scene.Mappers())
    {
      mapper->SetComputeNormalFromOpacity(true);
    }
    scene.Set("hooks.stage", 5);
    const auto opacityLit = scene.Draw();
    check(opacityLit.CountLit(Background) > 0 && !OnlyGreen(opacityLit),
      "isosurfaces of several volumes lit by the gradient of the opacity carry no gradient of "
      "the scalar");
    for (vtkGPUVolumeRayCastMapper* mapper : scene.Mappers())
    {
      mapper->SetComputeNormalFromOpacity(false);
    }
    for (vtkVolumeProperty* property : scene.Properties())
    {
      property->ShadeOff();
    }
    scene.Set("hooks.stage", 1);
    vtkNew<vtkPlane> plane;
    plane->SetOrigin(0, 0, 0);
    plane->SetNormal(0, 0, 1);
    for (vtkGPUVolumeRayCastMapper* mapper : scene.Mappers())
    {
      mapper->SetBlendModeToSlice();
    }
    for (vtkVolumeProperty* property : scene.Properties())
    {
      property->SetSliceFunction(plane);
    }
    const auto slices = scene.Draw();
    check(LitIn(slices, false) > 0 && LitIn(slices, true) > 0 && OnlyGreen(slices),
      "color() replaces the color of the slices of several volumes");
    for (vtkGPUVolumeRayCastMapper* mapper : scene.Mappers())
    {
      mapper->SetBlendModeToComposite();
    }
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
    SelectProbe(scene.SecondShader);
    scene.SecondShader->GetFragmentCustomUniforms()->SetUniformi("hooks.stage", 1);
    scene.SelectProbe();
    const auto firstValues = scene.Draw();
    check(!scene.Messages->GetWarning() && !OnlyGreen(firstValues),
      "volumes that select the same types draw with the values of the first");
    scene.Volume->VisibilityOff();
    const auto secondAlone = scene.Draw();
    check(LitIn(secondAlone, true) > 0 && OnlyGreen(secondAlone),
      "the values of the next volume are uploaded when the first leaves the pass");
  }

  // A volume that selects no type the ray caster takes selects nothing, so the types of the next
  // volume are used.
  {
    Scene scene(wavelet, true);
    scene.Shader->SetSlangSpecialization("IMaterial", "HostDrivenMaterial");
    SelectProbe(scene.SecondShader);
    scene.SecondShader->GetFragmentCustomUniforms()->SetUniformi("hooks.stage", 1);
    const auto drawn = scene.Draw();
    check(LitIn(drawn, false) > 0 && LitIn(drawn, true) > 0 && OnlyGreen(drawn),
      "the types of a later volume are used when an earlier one selects none the ray caster takes");
    const std::string warnings = scene.Messages->GetWarningMessage();
    check(warnings.find("Ignoring Slang specializations") != std::string::npos &&
        warnings.find("select different Slang types") == std::string::npos &&
        !scene.Messages->GetError(),
      "a volume that selects no type the ray caster takes warns of that only: " + warnings +
        scene.Messages->GetErrorMessage());
  }

  // Every type that the ray caster does not take is named by the mapper of the volume that
  // selects it: once, whatever the other volumes come to select.
  {
    Scene scene(wavelet, true);
    vtkNew<vtkTest::ErrorObserver> second;
    scene.SecondMapper->AddObserver(vtkCommand::WarningEvent, second);
    scene.Shader->SetSlangSpecialization("IMaterial", "HostDrivenMaterial");
    scene.Shader->SetSlangSpecialization("ILightingModel", "LambertLightingModel");
    scene.Draw();
    const std::string warnings = scene.Messages->GetWarningMessage();
    check(warnings.find("IMaterial = HostDrivenMaterial, ILightingModel = LambertLightingModel.") !=
          std::string::npos &&
        !second->GetWarning(),
      "the types that the ray caster does not take are named for the volume that selects "
      "them: " +
        warnings + second->GetWarningMessage());
    scene.Messages->Clear();
    scene.SecondShader->SetSlangSpecialization("ILightingModel", "LambertLighting");
    scene.Draw();
    check(
      second->GetWarningMessage().find("ILightingModel = LambertLighting.") != std::string::npos &&
        !scene.Messages->GetWarning(),
      "a type that another volume selects is named by its mapper and the others are not named "
      "again: " +
        second->GetWarningMessage() + scene.Messages->GetWarningMessage());
    second->Clear();
    scene.SecondShader->RemoveAllSlangSpecializations();
    scene.Draw();
    check(!scene.Messages->GetWarning() && !second->GetWarning(),
      "the types still selected are not named again when another volume selects none: " +
        scene.Messages->GetWarningMessage());
  }

  // A type that is no longer selected and then selected again is named again, also when no
  // volume asked for Slang in between.
  {
    Scene scene(wavelet);
    scene.Shader->SetSlangSpecialization("IMaterial", "HostDrivenMaterial");
    scene.Draw();
    const bool named = scene.Messages->GetWarningMessage().find(
                         "IMaterial = HostDrivenMaterial.") != std::string::npos;
    scene.Messages->Clear();
    scene.Shader->RemoveAllSlangSpecializations();
    scene.Draw();
    const bool silent = !scene.Messages->GetWarning();
    scene.Shader->SetSlangSpecialization("IMaterial", "HostDrivenMaterial");
    scene.Draw();
    check(named && silent &&
        scene.Messages->GetWarningMessage().find("IMaterial = HostDrivenMaterial.") !=
          std::string::npos,
      "a type the ray caster does not take is named again when it is selected again: " +
        scene.Messages->GetWarningMessage());
  }

  // Imported files are not watched, so a property with search paths compiles again when it is
  // modified. Two such properties still select the same types.
  {
    Scene scene(wavelet, true);
    scene.SelectProbe();
    SelectProbe(scene.SecondShader);
    scene.Shader->AddSlangSearchPath(".");
    scene.SecondShader->AddSlangSearchPath(".");
    scene.Set("hooks.stage", 1);
    const auto drawn = scene.Draw();
    scene.Shader->Modified();
    const auto again = scene.Draw();
    check(drawn.CountLit(Background) > 0 && OnlyGreen(drawn) &&
        DifferingFraction(drawn, again) <= 0.001,
      "a property with search paths draws the same after it is modified");
    check(!scene.Messages->GetWarning() && !scene.Messages->GetError(),
      "volumes that select the same types with the same search paths draw without a message: " +
        scene.Messages->GetWarningMessage() + scene.Messages->GetErrorMessage());
  }

  // A module that does not compile says why, and the default types draw the volume.
  const char* const brokenModule = "module broken; import slangkit_volume;\n"
                                   "public struct Broken : IVolumeShaderHooks {\n"
                                   "  public override void color(inout VolumeSample s) {"
                                   " s.color = undefinedTint; } };";
  {
    Scene scene(wavelet);
    scene.Shader->UseSlangOn();
    scene.Draw();
    scene.Shader->SetSlangModule(brokenModule);
    scene.Shader->SetSlangSpecialization("IVolumeShaderHooks", "Broken");
    const auto drawn = scene.DrawOnce();
    const std::string messages = scene.Messages->GetErrorMessage();
    check(messages.find("undefinedTint") != std::string::npos &&
        messages.find("default types") != std::string::npos,
      "a module that does not compile reports the error");
    check(DifferingFraction(plain, drawn) <= 0.001,
      "a module that does not compile leaves the volume as the default types draw it");
  }

  // The mapper of the volume whose types are used reports what is wrong with them. When that
  // volume leaves the pass, the mapper of the next one reports it of the same types.
  {
    Scene scene(wavelet, true);
    vtkNew<vtkTest::ErrorObserver> second;
    scene.SecondMapper->AddObserver(vtkCommand::ErrorEvent, second);
    for (vtkWebGPUShaderProperty* shader : { scene.Shader, scene.SecondShader })
    {
      shader->SetSlangModule(brokenModule);
      shader->SetSlangSpecialization("IVolumeShaderHooks", "Broken");
    }
    scene.Draw();
    check(scene.Messages->GetErrorMessage().find("undefinedTint") != std::string::npos &&
        !second->GetError(),
      "the mapper of the first volume reports a module that does not compile");
    scene.Renderer->RemoveVolume(scene.Volume);
    scene.Draw();
    check(second->GetErrorMessage().find("undefinedTint") != std::string::npos,
      "the mapper of the volume that takes over reports the module too: " +
        second->GetErrorMessage());
  }

  // So with volumes that select different types: the first one's mapper warns, and the mapper of
  // the one that is first once that volume leaves warns of the types that still differ.
  {
    Scene scene(wavelet, true);
    vtkNew<vtkGPUVolumeRayCastMapper> mapper;
    mapper->SetInputData(wavelet);
    vtkNew<vtkVolume> third;
    third->SetMapper(mapper);
    third->SetProperty(scene.SecondVolume->GetProperty());
    third->SetPosition(6.0 * Half, 0.0, 0.0);
    scene.Renderer->AddVolume(third);
    vtkNew<vtkTest::ErrorObserver> second;
    scene.SecondMapper->AddObserver(vtkCommand::WarningEvent, second);
    scene.SelectProbe();
    scene.SecondShader->SetSlangModule(Hooks);
    scene.SecondShader->SetSlangSpecialization("IVolumeShaderHooks", "Ramped");
    scene.SecondShader->SetSlangTexture("hooks.ramp", Flat(0, 255, 0));
    SelectProbe(vtkWebGPUShaderProperty::SafeDownCast(third->GetShaderProperty()));
    scene.Draw();
    check(scene.Messages->GetWarningMessage().find("select different Slang types") !=
          std::string::npos &&
        !second->GetWarning(),
      "the mapper of the first volume warns of volumes that select different types");
    scene.Renderer->RemoveVolume(scene.Volume);
    scene.Draw();
    check(second->GetWarningMessage().find("select different Slang types") != std::string::npos,
      "the mapper of the volume that takes over warns of the types that still differ");
  }

  // The warning comes again when the volumes select different types again, also when no volume
  // asked for Slang in between.
  {
    Scene scene(wavelet, true);
    const auto select = [&scene]()
    {
      scene.SelectProbe();
      scene.SecondShader->SetSlangModule(Hooks);
      scene.SecondShader->SetSlangSpecialization("IVolumeShaderHooks", "Ramped");
      scene.SecondShader->SetSlangTexture("hooks.ramp", Flat(0, 255, 0));
    };
    select();
    scene.Draw();
    const bool warned =
      scene.Messages->GetWarningMessage().find("select different Slang types") != std::string::npos;
    scene.Messages->Clear();
    for (vtkWebGPUShaderProperty* shader : { scene.Shader, scene.SecondShader })
    {
      shader->RemoveAllSlangSpecializations();
      shader->SetSlangModule("");
    }
    scene.Draw();
    const bool silent = !scene.Messages->GetWarning();
    select();
    scene.Draw();
    check(warned && silent &&
        scene.Messages->GetWarningMessage().find("select different Slang types") !=
          std::string::npos,
      "volumes that select different types again are warned of again: " +
        scene.Messages->GetWarningMessage());
  }

  // A module that Slang compiles into WGSL that WebGPU does not take says so, and the default
  // types draw the volume.
  {
    Scene scene(wavelet);
    scene.Shader->UseSlangOn();
    scene.Draw();
    scene.Shader->SetSlangModule(Hooks);
    scene.Shader->SetSlangSpecialization("IVolumeShaderHooks", "Derived");
    scene.Shader->SetSlangTexture("hooks.ramp", Flat(0, 255, 0));
    const auto drawn = scene.DrawOnce();
    const std::string messages = scene.Messages->GetErrorMessage();
    check(messages.find("WebGPU does not take the WGSL") != std::string::npos &&
        messages.find("default types") != std::string::npos,
      "a module whose WGSL WebGPU does not take reports the error: " + messages);
    check(DifferingFraction(plain, drawn) <= 0.001,
      "a module whose WGSL WebGPU does not take leaves the volume as the default types draw it");
  }
  {
    Scene scene(wavelet);
    scene.Shader->UseSlangOn();
    scene.Draw();
    scene.Shader->SetSlangModule(Hooks);
    scene.Shader->SetSlangSpecialization("IVolumeShaderHooks", "Counted");
    scene.Shader->SetSlangTexture("hooks.counts", Flat(0, 255, 0));
    const auto drawn = scene.DrawOnce();
    const std::string messages = scene.Messages->GetErrorMessage();
    check(messages.find("WebGPU does not take the pipeline") != std::string::npos &&
        messages.find("default types") != std::string::npos,
      "a module whose pipeline WebGPU does not take reports the error: " + messages);
    check(DifferingFraction(plain, drawn) <= 0.001,
      "a module whose pipeline WebGPU does not take leaves the volume as the default types draw "
      "it");
  }

  // A pipeline is turned down for what is bound to the fields, so the same types are used once
  // the property binds what WebGPU takes. A device without float32-filterable does not filter a
  // texture of floats, which the texture is marked as here.
  {
    Scene scene(wavelet);
    scene.Shader->SetSlangModule(Hooks);
    scene.Shader->SetSlangSpecialization("IVolumeShaderHooks", "Crossed");
    auto ramp = Flat(255, 255, 255);
    ramp->InterpolateOn();
    auto other = Flat(0, 255, 0);
    scene.Shader->SetSlangTexture("hooks.ramp", ramp);
    scene.Shader->SetSlangTexture("hooks.other", other);
    const auto crossed = scene.Draw();
    check(crossed.CountLit(Background) > 0 && OnlyGreen(crossed) && !scene.Messages->GetError(),
      "a hook samples a texture with the sampler of another: " + scene.Messages->GetErrorMessage());
    auto* loaded = vtkWebGPUTexture::SafeDownCast(other);
    if (loaded == nullptr || loaded->GetDeviceResource() == nullptr)
    {
      return Fail("the texture of a field is a vtkWebGPUTexture that is loaded once drawn");
    }
    loaded->GetDeviceResource()->SetSampleType(
      vtkWebGPURenderTextureDeviceResource::TextureSampleType::UNFILTERABLE_FLOAT);
    const auto unfiltered = scene.DrawOnce();
    const std::string messages = scene.Messages->GetErrorMessage();
    check(messages.find("WebGPU does not take the pipeline") != std::string::npos &&
        DifferingFraction(plain, unfiltered) <= 0.001,
      "a pipeline that WebGPU does not take with what is bound reports it and the default "
      "types draw the volume: " +
        messages);
    scene.Messages->Clear();
    ramp->InterpolateOff();
    check(DifferingFraction(crossed, scene.DrawOnce()) <= 0.001 && !scene.Messages->GetError(),
      "the types are used again once what is bound makes a pipeline that WebGPU takes: " +
        scene.Messages->GetErrorMessage());
  }

  // A file that the module imports through a search path is read again when the property is
  // modified: through an edit that breaks it, which the default types cover, and one that mends
  // it.
  {
    vtkNew<vtkTesting> testing;
    testing->AddArguments(argc, argv);
    const std::filesystem::path directory =
      std::filesystem::path(testing->GetTempDirectory()) / "TestSlangVolumeHooks";
    std::filesystem::create_directories(directory);
    const auto write = [&directory](const std::string& body)
    {
      std::ofstream file(directory / "volume_hook_tint.slang", std::ios::binary | std::ios::trunc);
      file << "module volume_hook_tint;\npublic float3 hookTint() { return " << body << "; }\n";
    };
    Scene scene(wavelet);
    scene.Shader->SetSlangModule("module test_volume_imported;\n"
                                 "import slangkit_volume;\n"
                                 "import volume_hook_tint;\n"
                                 "public struct Imported : IVolumeShaderHooks {\n"
                                 "  public override void color(inout VolumeSample s) {"
                                 " s.color = hookTint(); } };");
    scene.Shader->SetSlangSpecialization("IVolumeShaderHooks", "Imported");
    scene.Shader->AddSlangSearchPath(directory.string().c_str());
    write("float3(0.f, 1.f, 0.f)");
    const auto green = scene.Draw();
    check(green.CountLit(Background) > 0 && OnlyGreen(green) && !scene.Messages->GetError(),
      "a hook calls a module that a search path finds: " + scene.Messages->GetErrorMessage());
    write("undefinedTint");
    scene.Shader->Modified();
    const auto broken = scene.DrawOnce();
    check(scene.Messages->GetErrorMessage().find("undefinedTint") != std::string::npos &&
        DifferingFraction(plain, broken) <= 0.001,
      "an imported file edited into an error reports it and the default types draw the volume");
    write("float3(0.f, 0.f, 1.f)");
    scene.Shader->Modified();
    const auto blue = scene.Draw();
    check(blue.CountLit(Background) > 0 && DifferingFraction(plain, blue) > 0.01 &&
        DifferingFraction(green, blue) > 0.01,
      "an imported file edited again is read again");

    // Two properties that select the same with the same search paths each keep what they
    // compiled, so that drawing one and then the other compiles neither again. Compiling again
    // would read the file, which is edited in between.
    write("float3(0.f, 1.f, 0.f)");
    Scene pair(wavelet, true);
    for (vtkWebGPUShaderProperty* shader : { pair.Shader, pair.SecondShader })
    {
      shader->SetSlangModule(scene.Shader->GetSlangModule());
      shader->SetSlangSpecialization("IVolumeShaderHooks", "Imported");
      shader->AddSlangSearchPath(directory.string().c_str());
    }
    const auto both = pair.Draw();
    pair.Volume->VisibilityOff();
    pair.Draw();
    write("float3(0.f, 0.f, 1.f)");
    pair.Volume->VisibilityOn();
    const auto back = pair.Draw();
    check(
      both.CountLit(Background) > 0 && OnlyGreen(both) && DifferingFraction(both, back) <= 0.001,
      "a property with search paths keeps what it compiled while another one is drawn");
  }

  // The default types that cover for a module that does not compile are the program of a pass
  // without hooks, also where it differs from that of a pass with them: in the cells under the
  // empty space threshold where two volumes overlap.
  {
    Scene scene(wavelet, true);
    double range[2];
    wavelet->GetScalarRange(range);
    auto halves = vtkSmartPointer<vtkImageData>::New();
    halves->SetOrigin(wavelet->GetOrigin());
    halves->SetExtent(wavelet->GetExtent());
    halves->AllocateScalars(VTK_FLOAT, 1);
    auto* scalars = static_cast<float*>(halves->GetScalarPointer());
    for (vtkIdType i = 0; i < halves->GetNumberOfPoints(); ++i)
    {
      scalars[i] = static_cast<float>(i % (2 * Half + 1) < 16 ? range[0] : range[1]);
    }
    vtkNew<vtkPiecewiseFunction> faint;
    faint->AddPoint(range[0], 0.0009);
    faint->AddPoint(range[1], 0.5);
    scene.SecondMapper->SetInputData(halves);
    scene.SecondVolume->GetProperty()->SetScalarOpacity(faint);
    scene.SecondVolume->GetProperty()->SetScalarOpacityUnitDistance(0.05);
    scene.SecondVolume->SetPosition(0.0, 0.0, 0.0);
    scene.Shader->UseSlangOn();
    const auto ordinary = scene.Draw();
    scene.Shader->SetSlangModule("module broken_overlap; import slangkit_volume;\n"
                                 "public struct Broken : IVolumeShaderHooks {\n"
                                 "  public override void color(inout VolumeSample s) {"
                                 " s.color = undefinedTint; } };");
    scene.Shader->SetSlangSpecialization("IVolumeShaderHooks", "Broken");
    const auto covered = scene.DrawOnce();
    check(scene.Messages->GetErrorMessage().find("undefinedTint") != std::string::npos &&
        ordinary.CountLit(Background) > 0 && DifferingFraction(ordinary, covered) <= 0.001,
      "a module that does not compile leaves overlapping volumes as the default types draw them");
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
