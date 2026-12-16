// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
// The Slang ray caster against the WGSL one, feature by feature: each variant draws one scene with
// both and asks that no more than one pixel in a thousand differ.

#include "vtkWebGPUVolumeTestHelpers.h"

#include "vtkActor.h"
#include "vtkCamera.h"
#include "vtkCellData.h"
#include "vtkColorTransferFunction.h"
#include "vtkContourValues.h"
#include "vtkFloatArray.h"
#include "vtkGPUVolumeRayCastMapper.h"
#include "vtkImageData.h"
#include "vtkLight.h"
#include "vtkPiecewiseFunction.h"
#include "vtkPlane.h"
#include "vtkPointData.h"
#include "vtkPolyDataMapper.h"
#include "vtkRTAnalyticSource.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkSlangShaderManager.h"
#include "vtkSphereSource.h"
#include "vtkStringOutputWindow.h"
#include "vtkTesting.h"
#include "vtkUnsignedCharArray.h"
#include "vtkVolume.h"
#include "vtkVolumeProperty.h"
#include "vtkWebGPUShaderProperty.h"

#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <iostream>
#include <string>
#include <vector>

namespace
{
constexpr int Size = 160;
constexpr int Half = 12;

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

/// A volume laid out like \a image whose point values come from \a value(x, y, z).
vtkSmartPointer<vtkImageData> Like(vtkImageData* image, int components, int type,
  const std::function<double(int, int, int, int)>& value)
{
  int extent[6];
  image->GetExtent(extent);
  auto result = vtkSmartPointer<vtkImageData>::New();
  result->SetExtent(extent);
  result->SetSpacing(image->GetSpacing());
  result->SetOrigin(image->GetOrigin());
  result->AllocateScalars(type, components);
  vtkDataArray* scalars = result->GetPointData()->GetScalars();
  vtkIdType at = 0;
  for (int z = extent[4]; z <= extent[5]; ++z)
  {
    for (int y = extent[2]; y <= extent[3]; ++y)
    {
      for (int x = extent[0]; x <= extent[1]; ++x, ++at)
      {
        for (int c = 0; c < components; ++c)
        {
          scalars->SetComponent(at, c, value(x, y, z, c));
        }
      }
    }
  }
  return result;
}

vtkGPUVolumeRayCastMapper* AddVolume(
  vtkRenderer* renderer, vtkImageData* image, vtkVolumeProperty* property = nullptr)
{
  double range[2];
  image->GetScalarRange(range);
  auto fallback = vtkWebGPUVolumeTest::MakeProperty(range);
  vtkNew<vtkGPUVolumeRayCastMapper> mapper;
  mapper->SetInputData(image);
  vtkNew<vtkVolume> volume;
  volume->SetMapper(mapper);
  volume->SetProperty(property ? property : fallback.Get());
  renderer->AddVolume(volume);
  return mapper;
}

vtkVolumeProperty* PropertyOf(vtkRenderer* renderer)
{
  return vtkVolume::SafeDownCast(renderer->GetVolumes()->GetItemAsObject(0))->GetProperty();
}

vtkSmartPointer<vtkColorTransferFunction> Ramp(double low, double high, const double rgb[3])
{
  auto color = vtkSmartPointer<vtkColorTransferFunction>::New();
  color->AddRGBPoint(low, 0.1 * rgb[0], 0.1 * rgb[1], 0.1 * rgb[2]);
  color->AddRGBPoint(high, rgb[0], rgb[1], rgb[2]);
  return color;
}

vtkSmartPointer<vtkPiecewiseFunction> Opacity(double low, double high, double peak)
{
  auto opacity = vtkSmartPointer<vtkPiecewiseFunction>::New();
  opacity->AddPoint(low, 0.0);
  opacity->AddPoint(high, peak);
  return opacity;
}

double Range(vtkImageData* image, int which)
{
  double range[2];
  image->GetScalarRange(range);
  return range[which];
}

double Mid(vtkImageData* image)
{
  return 0.5 * (Range(image, 0) + Range(image, 1));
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

/// Fraction of values of two images further apart than \a tolerance.
double DifferingValues(vtkImageData* a, vtkImageData* b, double tolerance)
{
  vtkDataArray* left = a->GetPointData()->GetScalars();
  vtkDataArray* right = b->GetPointData()->GetScalars();
  if (!left || !right || left->GetNumberOfValues() != right->GetNumberOfValues() ||
    left->GetNumberOfValues() == 0)
  {
    return 1.0;
  }
  vtkIdType differing = 0;
  const int components = left->GetNumberOfComponents();
  for (vtkIdType i = 0; i < left->GetNumberOfTuples(); ++i)
  {
    for (int c = 0; c < components; ++c)
    {
      differing += std::abs(left->GetComponent(i, c) - right->GetComponent(i, c)) > tolerance;
    }
  }
  return static_cast<double>(differing) / static_cast<double>(left->GetNumberOfValues());
}

struct Variant
{
  std::string Name;
  std::function<void(vtkRenderer*, vtkImageData*)> Setup;
  bool KeepCamera = false;
};
}

int TestSlangVolumeParity(int, char*[])
{
  if (!vtkSlangShaderManager::IsSlangAvailable())
  {
    std::cout << "Slang is unavailable; skipping.\n";
    return VTK_SKIP_RETURN_CODE;
  }

  const auto dump = std::filesystem::temp_directory_path() / "TestSlangVolumeParity";
  std::filesystem::remove_all(dump);
#ifdef _WIN32
  _putenv_s("SLANGKIT_DUMP_DIR", dump.string().c_str());
#else
  setenv("SLANGKIT_DUMP_DIR", dump.string().c_str(), 1);
#endif

  vtkNew<vtkStringOutputWindow> output;
  vtkOutputWindow::SetInstance(output);

  const auto wavelet = Wavelet();
  const double red[3] = { 1.0, 0.3, 0.2 };
  const double green[3] = { 0.3, 1.0, 0.4 };
  const double blue[3] = { 0.3, 0.5, 1.0 };

  const std::vector<Variant> variants = {
    { "composite", [](vtkRenderer* r, vtkImageData* w) { AddVolume(r, w); } },
    { "composite with fixed steps",
      [](vtkRenderer* r, vtkImageData* w)
      {
        auto* mapper = AddVolume(r, w);
        mapper->SetAutoAdjustSampleDistances(false);
        mapper->SetSampleDistance(0.5);
      } },
    { "shaded composite",
      [](vtkRenderer* r, vtkImageData* w)
      {
        AddVolume(r, w);
        PropertyOf(r)->ShadeOn();
        PropertyOf(r)->SetSpecular(0.4);
        PropertyOf(r)->SetSpecularPower(20);
      } },
    { "normals from opacity",
      [](vtkRenderer* r, vtkImageData* w)
      {
        AddVolume(r, w)->SetComputeNormalFromOpacity(true);
        PropertyOf(r)->ShadeOn();
      } },
    { "gradient opacity",
      [](vtkRenderer* r, vtkImageData* w)
      {
        AddVolume(r, w);
        PropertyOf(r)->SetGradientOpacity(Opacity(0.0, 30.0, 1.0));
        PropertyOf(r)->DisableGradientOpacityOff();
      } },
    { "maximum intensity",
      [](vtkRenderer* r, vtkImageData* w) { AddVolume(r, w)->SetBlendModeToMaximumIntensity(); } },
    { "minimum intensity",
      [](vtkRenderer* r, vtkImageData* w)
      {
        // The darkest sample decides, so make the low end of the range the visible one.
        AddVolume(r, w)->SetBlendModeToMinimumIntensity();
        vtkNew<vtkPiecewiseFunction> opacity;
        opacity->AddPoint(Range(w, 0), 0.9);
        opacity->AddPoint(Range(w, 1), 0.0);
        PropertyOf(r)->SetScalarOpacity(opacity);
      } },
    { "average intensity",
      [](vtkRenderer* r, vtkImageData* w)
      {
        auto* mapper = AddVolume(r, w);
        mapper->SetBlendModeToAverageIntensity();
        mapper->SetAverageIPScalarRange(Mid(w), Range(w, 1));
      } },
    { "additive",
      [](vtkRenderer* r, vtkImageData* w) { AddVolume(r, w)->SetBlendModeToAdditive(); } },
    { "isosurfaces",
      [](vtkRenderer* r, vtkImageData* w)
      {
        AddVolume(r, w)->SetBlendModeToIsoSurface();
        PropertyOf(r)->GetIsoSurfaceValues()->SetNumberOfContours(2);
        PropertyOf(r)->GetIsoSurfaceValues()->SetValue(0, Mid(w));
        PropertyOf(r)->GetIsoSurfaceValues()->SetValue(1, 0.5 * (Mid(w) + Range(w, 1)));
        PropertyOf(r)->ShadeOn();
      } },
    { "slice",
      [](vtkRenderer* r, vtkImageData* w)
      {
        AddVolume(r, w)->SetBlendModeToSlice();
        vtkNew<vtkPlane> plane;
        plane->SetOrigin(0, 0, 0);
        plane->SetNormal(1, 1, 0.5);
        PropertyOf(r)->SetSliceFunction(plane);
      } },
    { "cropping",
      [](vtkRenderer* r, vtkImageData* w)
      {
        auto* mapper = AddVolume(r, w);
        mapper->CroppingOn();
        mapper->SetCroppingRegionPlanes(-6, 6, -6, 6, -6, 6);
        mapper->SetCroppingRegionFlagsToCross();
      } },
    { "clipping plane",
      [](vtkRenderer* r, vtkImageData* w)
      {
        vtkNew<vtkPlane> plane;
        plane->SetOrigin(0, 0, 0);
        plane->SetNormal(-1, 0.3, 0.2);
        AddVolume(r, w)->AddClippingPlane(plane);
      } },
    { "binary mask",
      [](vtkRenderer* r, vtkImageData* w)
      {
        auto* mapper = AddVolume(r, w);
        mapper->SetMaskInput(Like(
          w, 1, VTK_UNSIGNED_CHAR, [](int x, int, int z, int) { return x + z < 0 ? 255 : 0; }));
        mapper->SetMaskTypeToBinary();
      } },
    { "label map",
      [&](vtkRenderer* r, vtkImageData* w)
      {
        auto* mapper = AddVolume(r, w);
        mapper->SetMaskInput(
          Like(w, 1, VTK_UNSIGNED_CHAR, [](int x, int, int, int) { return x < 0 ? 1 : 2; }));
        mapper->SetMaskTypeToLabelMap();
        mapper->SetMaskBlendFactor(0.8);
        PropertyOf(r)->SetLabelColor(1, Ramp(Range(w, 0), Range(w, 1), red));
        PropertyOf(r)->SetLabelScalarOpacity(1, Opacity(Range(w, 0), Range(w, 1), 0.5));
        PropertyOf(r)->SetLabelColor(2, Ramp(Range(w, 0), Range(w, 1), green));
        PropertyOf(r)->SetLabelScalarOpacity(2, Opacity(Range(w, 0), Range(w, 1), 0.3));
      } },
    { "two dimensional transfer function",
      [](vtkRenderer* r, vtkImageData* w)
      {
        AddVolume(r, w);
        vtkNew<vtkImageData> table;
        table->SetDimensions(128, 64, 1);
        table->AllocateScalars(VTK_FLOAT, 4);
        auto* values = vtkFloatArray::SafeDownCast(table->GetPointData()->GetScalars());
        for (int j = 0; j < 64; ++j)
        {
          for (int i = 0; i < 128; ++i)
          {
            const float x = i / 127.f;
            const float y = j / 63.f;
            const float rgba[4] = { x, 1.f - y, 0.5f * y, 0.4f * x * (1.f - 0.5f * y) };
            values->SetTypedTuple(j * 128 + i, rgba);
          }
        }
        PropertyOf(r)->SetTransferFunctionMode(vtkVolumeProperty::TF_2D);
        PropertyOf(r)->SetTransferFunction2D(table);
      } },
    { "two independent components",
      [&](vtkRenderer* r, vtkImageData* w)
      {
        const double low = Range(w, 0);
        const double high = Range(w, 1);
        auto* scalars = w->GetPointData()->GetScalars();
        auto image = Like(w, 2, VTK_FLOAT,
          [&](int x, int y, int z, int c)
          {
            const vtkIdType at =
              ((z + Half) * (2 * Half + 1) + (y + Half)) * (2 * Half + 1) + x + Half;
            const double value = scalars->GetComponent(at, 0);
            return c == 0 ? value : low + high - value;
          });
        vtkNew<vtkVolumeProperty> property;
        property->IndependentComponentsOn();
        property->SetColor(0, Ramp(low, high, red));
        property->SetScalarOpacity(0, Opacity(low, high, 0.5));
        property->SetColor(1, Ramp(low, high, blue));
        property->SetScalarOpacity(1, Opacity(low, high, 0.4));
        property->SetComponentWeight(1, 0.7);
        property->SetInterpolationTypeToLinear();
        AddVolume(r, image, property);
      } },
    { "dependent colour components",
      [&](vtkRenderer* r, vtkImageData* w)
      {
        const double low = Range(w, 0);
        const double high = Range(w, 1);
        auto* scalars = w->GetPointData()->GetScalars();
        auto image = Like(w, 4, VTK_UNSIGNED_CHAR,
          [&](int x, int y, int z, int c)
          {
            if (c < 3)
            {
              return 255.0 * ((c == 0 ? x : c == 1 ? y : z) + Half) / (2 * Half);
            }
            const vtkIdType at =
              ((z + Half) * (2 * Half + 1) + (y + Half)) * (2 * Half + 1) + x + Half;
            return 255.0 * (scalars->GetComponent(at, 0) - low) / (high - low);
          });
        vtkNew<vtkVolumeProperty> property;
        property->IndependentComponentsOff();
        property->SetScalarOpacity(Opacity(0, 255, 0.5));
        property->SetInterpolationTypeToLinear();
        AddVolume(r, image, property);
      } },
    { "overlapping volumes",
      [&](vtkRenderer* r, vtkImageData* w)
      {
        AddVolume(r, w);
        vtkNew<vtkVolumeProperty> property;
        property->SetColor(Ramp(Range(w, 0), Range(w, 1), blue));
        property->SetScalarOpacity(Opacity(Range(w, 0), Range(w, 1), 0.5));
        property->SetInterpolationTypeToLinear();
        AddVolume(r, w, property);
        vtkVolume::SafeDownCast(r->GetVolumes()->GetItemAsObject(1))->SetPosition(7, 5, 0);
      } },
    { "overlapping volumes, one under the empty space threshold",
      [&](vtkRenderer* r, vtkImageData* w)
      {
        // With adaptive sampling, empty space skipping leaves out cells whose opacity is at or
        // under a threshold: here half of the second volume, where it is alone. Where the first
        // keeps the ray from skipping they are sampled, and over a short unit distance their
        // opacity shows.
        AddVolume(r, w);
        const double low = Range(w, 0);
        const double high = Range(w, 1);
        auto halves =
          Like(w, 1, VTK_FLOAT, [low, high](int x, int, int, int) { return x < 4 ? low : high; });
        vtkNew<vtkPiecewiseFunction> faint;
        faint->AddPoint(low, 0.0009);
        faint->AddPoint(high, 0.5);
        vtkNew<vtkVolumeProperty> property;
        property->SetColor(Ramp(low, high, blue));
        property->SetScalarOpacity(faint);
        property->SetScalarOpacityUnitDistance(0.05);
        property->SetInterpolationTypeToLinear();
        AddVolume(r, halves, property);
      } },
    { "opaque geometry",
      [](vtkRenderer* r, vtkImageData* w)
      {
        AddVolume(r, w);
        vtkNew<vtkSphereSource> sphere;
        sphere->SetCenter(4, 0, 0);
        sphere->SetRadius(7);
        sphere->SetThetaResolution(32);
        sphere->SetPhiResolution(32);
        vtkNew<vtkPolyDataMapper> mapper;
        mapper->SetInputConnection(sphere->GetOutputPort());
        vtkNew<vtkActor> actor;
        actor->SetMapper(mapper);
        r->AddActor(actor);
      } },
    { "nearest interpolation",
      [](vtkRenderer* r, vtkImageData* w)
      {
        AddVolume(r, w);
        PropertyOf(r)->SetInterpolationTypeToNearest();
      } },
    { "sixteen bit integers",
      [](vtkRenderer* r, vtkImageData* w)
      {
        AddVolume(r,
          Like(w, 1, VTK_UNSIGNED_SHORT, [w](int x, int y, int z, int)
            { return 200.0 * w->GetScalarComponentAsDouble(x, y, z, 0); }));
      } },
    { "cell data",
      [](vtkRenderer* r, vtkImageData* w)
      {
        double low = Range(w, 0);
        double high = Range(w, 1);
        vtkNew<vtkImageData> cells;
        cells->SetExtent(-Half, Half, -Half, Half, -Half, Half);
        vtkNew<vtkFloatArray> values;
        values->SetName("cells");
        values->SetNumberOfTuples(cells->GetNumberOfCells());
        for (vtkIdType i = 0; i < cells->GetNumberOfCells(); ++i)
        {
          const int n = 2 * Half;
          const double x = i % n - Half + 0.5;
          const double y = (i / n) % n - Half + 0.5;
          const double z = i / (n * n) - Half + 0.5;
          values->SetValue(
            i, low + (high - low) * std::abs(std::sin(0.3 * x + 0.2 * y - 0.25 * z)));
        }
        cells->GetCellData()->SetScalars(values);
        double range[2] = { low, high };
        auto property = vtkWebGPUVolumeTest::MakeProperty(range);
        AddVolume(r, cells, property);
        vtkGPUVolumeRayCastMapper::SafeDownCast(
          vtkVolume::SafeDownCast(r->GetVolumes()->GetItemAsObject(0))->GetMapper())
          ->SetScalarModeToUseCellData();
      } },
    { "positional spot light",
      [](vtkRenderer* r, vtkImageData* w)
      {
        AddVolume(r, w);
        PropertyOf(r)->ShadeOn();
        vtkNew<vtkLight> light;
        light->SetPositional(true);
        light->SetPosition(30, 30, 30);
        light->SetFocalPoint(0, 0, 0);
        light->SetConeAngle(40);
        light->SetAttenuationValues(1, 0.01, 0);
        r->AddLight(light);
        vtkNew<vtkLight> fill;
        fill->SetLightTypeToSceneLight();
        fill->SetPosition(-20, 10, 40);
        fill->SetIntensity(0.4);
        r->AddLight(fill);
      } },
    { "scattering",
      [](vtkRenderer* r, vtkImageData* w)
      {
        auto* mapper = AddVolume(r, w);
        mapper->SetVolumetricScatteringBlending(2.0);
        mapper->SetGlobalIlluminationReach(1.0);
        PropertyOf(r)->ShadeOn();
      } },
    { "scattering part of the way from the camera",
      [](vtkRenderer* r, vtkImageData* w)
      {
        auto* mapper = AddVolume(r, w);
        mapper->SetVolumetricScatteringBlending(2.0);
        mapper->SetGlobalIlluminationReach(0.7);
        PropertyOf(r)->ShadeOn();
      } },
    { "scattering part of the way, forward, from a scene light",
      [](vtkRenderer* r, vtkImageData* w)
      {
        auto* mapper = AddVolume(r, w);
        mapper->SetVolumetricScatteringBlending(1.2);
        mapper->SetGlobalIlluminationReach(0.5);
        PropertyOf(r)->ShadeOn();
        PropertyOf(r)->SetScatteringAnisotropy(0.5);
        vtkNew<vtkLight> light;
        light->SetLightTypeToSceneLight();
        light->SetPosition(30, 40, 10);
        light->SetFocalPoint(0, 0, 0);
        r->AddLight(light);
      } },
    { "scattering from a point light and a spot light",
      [](vtkRenderer* r, vtkImageData* w)
      {
        auto* mapper = AddVolume(r, w);
        mapper->SetVolumetricScatteringBlending(2.0);
        mapper->SetGlobalIlluminationReach(1.0);
        PropertyOf(r)->ShadeOn();
        vtkNew<vtkLight> point;
        point->SetLightTypeToSceneLight();
        point->SetPositional(true);
        point->SetConeAngle(180);
        point->SetPosition(25, 30, 20);
        point->SetFocalPoint(0, 0, 0);
        r->AddLight(point);
        vtkNew<vtkLight> spot;
        spot->SetLightTypeToSceneLight();
        spot->SetPositional(true);
        spot->SetConeAngle(40);
        spot->SetPosition(-30, 20, 30);
        spot->SetFocalPoint(0, 0, 0);
        spot->SetAttenuationValues(1, 0.01, 0);
        spot->SetIntensity(0.6);
        r->AddLight(spot);
      } },
    { "scattering from six lights",
      [](vtkRenderer* r, vtkImageData* w)
      {
        auto* mapper = AddVolume(r, w);
        mapper->SetVolumetricScatteringBlending(2.0);
        mapper->SetGlobalIlluminationReach(1.0);
        PropertyOf(r)->ShadeOn();
        // More than a slab of the light volume holds.
        for (int i = 0; i < 6; ++i)
        {
          vtkNew<vtkLight> light;
          light->SetLightTypeToSceneLight();
          light->SetPosition(40.0 * std::cos(i), 30.0, 40.0 * std::sin(i));
          light->SetFocalPoint(0, 0, 0);
          light->SetIntensity(0.25);
          r->AddLight(light);
        }
      } },
    { "scattering between two volumes",
      [](vtkRenderer* r, vtkImageData* w)
      {
        for (int i = 0; i < 2; ++i)
        {
          auto* mapper = AddVolume(r, w);
          mapper->SetVolumetricScatteringBlending(2.0);
          mapper->SetGlobalIlluminationReach(1.0);
          auto* volume = vtkVolume::SafeDownCast(r->GetVolumes()->GetItemAsObject(i));
          volume->GetProperty()->ShadeOn();
          volume->SetPosition(i * 1.5 * Half, 0.0, 0.0);
        }
        vtkNew<vtkLight> light;
        light->SetLightTypeToSceneLight();
        light->SetPosition(60, 20, 10);
        light->SetFocalPoint(0, 0, 0);
        r->AddLight(light);
      } },
    { "camera inside",
      [](vtkRenderer* r, vtkImageData* w)
      {
        AddVolume(r, w);
        r->GetActiveCamera()->SetPosition(0, 0, 3);
        r->GetActiveCamera()->SetFocalPoint(0, 0, -10);
        r->ResetCameraClippingRange();
      },
      true },
  };

  int result = EXIT_SUCCESS;
  bool checkedClass = false;

  // A shader property that carries a Slang module asks for the Slang ray caster without the
  // switch, as it does for a polydata mapper. This comes first: the program is compiled once in
  // a process, and its dump is how the test sees that it was.
  {
    vtkNew<vtkRenderWindow> window;
    window->SetSize(Size, Size);
    window->SetShowWindow(false);
    window->SetUseOffScreenBuffers(true);
    vtkNew<vtkRenderer> renderer;
    window->AddRenderer(renderer);
    AddVolume(renderer, wavelet);
    auto* volume = vtkVolume::SafeDownCast(renderer->GetVolumes()->GetItemAsObject(0));
    auto* shader = vtkWebGPUShaderProperty::SafeDownCast(volume->GetShaderProperty());
    if (shader == nullptr)
    {
      return Fail("this test needs the WebGPU shader property");
    }
    shader->SetSlangModule("module parity_request;");
    vtkWebGPUShaderProperty::GlobalUseSlangOff();
    window->Render();
    if (!std::filesystem::exists(dump / "VolumeRayCast"))
    {
      result = Fail("a volume whose shader property has a Slang module was not drawn from Slang");
    }
  }

  // A lone volume that fits is kept whole, as one texture; the second round makes it bricks.
  for (const bool bricks : { false, true })
  {
#ifdef _WIN32
    _putenv_s("VTK_WEBGPU_VOLUME_NO_WHOLE_TEXTURE", bricks ? "1" : "");
#else
    if (bricks)
    {
      setenv("VTK_WEBGPU_VOLUME_NO_WHOLE_TEXTURE", "1", 1);
    }
    else
    {
      unsetenv("VTK_WEBGPU_VOLUME_NO_WHOLE_TEXTURE");
    }
#endif
    for (const auto& variant : variants)
    {
      const std::string name = variant.Name + (bricks ? " (bricks)" : "");
      vtkNew<vtkRenderWindow> window;
      window->SetSize(Size, Size);
      window->SetShowWindow(false);
      window->SetUseOffScreenBuffers(true);
      vtkNew<vtkRenderer> renderer;
      renderer->SetBackground(0.1, 0.1, 0.15);
      window->AddRenderer(renderer);
      variant.Setup(renderer, wavelet);
      if (!variant.KeepCamera)
      {
        renderer->ResetCamera();
        renderer->GetActiveCamera()->Azimuth(30);
        renderer->GetActiveCamera()->Elevation(20);
        renderer->ResetCameraClippingRange();
      }
      if (!checkedClass)
      {
        auto* volume = vtkVolume::SafeDownCast(renderer->GetVolumes()->GetItemAsObject(0));
        if (!vtkWebGPUVolumeTest::CheckClass(volume->GetMapper(), "vtkWebGPUVolumeRayCastMapper"))
        {
          return Fail("this test needs the WebGPU volume mapper");
        }
        checkedClass = true;
      }

      const std::size_t mark = output->GetOutput().size();
      vtkWebGPUShaderProperty::GlobalUseSlangOff();
      window->Render();
      window->Render();
      const auto wgsl = vtkWebGPUVolumeTest::Capture(window);
      vtkWebGPUShaderProperty::GlobalUseSlangOn();
      window->Render();
      window->Render();
      const auto slang = vtkWebGPUVolumeTest::Capture(window);
      vtkWebGPUShaderProperty::GlobalUseSlangOff();

      const std::string messages = output->GetOutput().substr(mark);
      if (messages.find("Slang shading") != std::string::npos)
      {
        result = Fail(name + ": " + messages);
      }
      if (!std::filesystem::exists(dump / "VolumeRayCast"))
      {
        result = Fail(name + ": the ray caster did not compile through Slang");
      }
      const double background[3] = { 0.1, 0.1, 0.15 };
      const double differing = DifferingFraction(wgsl, slang);
      std::cout << name << ": " << 100 * differing << "% of pixels differ, "
                << wgsl.CountLit(background) << " lit\n";
      if (wgsl.CountLit(background) == 0)
      {
        result = Fail(name + ": nothing was drawn");
      }
      if (differing > 0.001)
      {
        result = Fail(
          name + ": Slang differs from WGSL in " + std::to_string(100 * differing) + "% of pixels");
      }
    }
  }
#ifndef _WIN32
  unsetenv("VTK_WEBGPU_VOLUME_NO_WHOLE_TEXTURE");
#else
  _putenv_s("VTK_WEBGPU_VOLUME_NO_WHOLE_TEXTURE", "");
#endif

  // RenderToImage swaps the selection ids for the first hit depth, which the Slang program picks
  // with a define. Compare what the mapper hands back.
  {
    vtkNew<vtkRenderWindow> window;
    window->SetSize(Size, Size);
    window->SetShowWindow(false);
    window->SetUseOffScreenBuffers(true);
    vtkNew<vtkRenderer> renderer;
    window->AddRenderer(renderer);
    auto* mapper = AddVolume(renderer, wavelet);
    PropertyOf(renderer)->ShadeOn();
    mapper->RenderToImageOn();
    renderer->ResetCamera();
    renderer->GetActiveCamera()->Azimuth(30);
    renderer->ResetCameraClippingRange();

    vtkNew<vtkImageData> wgslColor, wgslDepth, slangColor, slangDepth;
    vtkWebGPUShaderProperty::GlobalUseSlangOff();
    window->Render();
    window->Render();
    mapper->GetColorImage(wgslColor);
    mapper->GetDepthImage(wgslDepth);
    vtkWebGPUShaderProperty::GlobalUseSlangOn();
    window->Render();
    window->Render();
    mapper->GetColorImage(slangColor);
    mapper->GetDepthImage(slangDepth);
    vtkWebGPUShaderProperty::GlobalUseSlangOff();

    const double colorDiffering = DifferingValues(wgslColor, slangColor, 1.0);
    const double depthDiffering = DifferingValues(
      wgslDepth, slangDepth, wgslDepth->GetScalarType() == VTK_FLOAT ? 1.0e-5 : 1.0);
    std::cout << "render to image: " << 100 * colorDiffering << "% of colour values and "
              << 100 * depthDiffering << "% of depth values differ\n";
    if (colorDiffering > 0.001 || depthDiffering > 0.001)
    {
      result = Fail("render to image: the Slang images differ from the WGSL ones");
    }
  }

  std::filesystem::remove_all(dump);
  return result;
}
