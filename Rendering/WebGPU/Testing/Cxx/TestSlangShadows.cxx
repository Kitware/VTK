// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
// Checks that the Slang programs draw the shadows of the renderer as the WGSL shaders do, and that
// a user's module changes them through the shadow() hook of IShaderHooks.

#include "vtkActor.h"
#include "vtkAssembly.h"
#include "vtkCamera.h"
#include "vtkCommand.h"
#include "vtkCompositeDataDisplayAttributes.h"
#include "vtkCompositePolyDataMapper.h"
#include "vtkCubeSource.h"
#include "vtkImageActor.h"
#include "vtkImageData.h"
#include "vtkInformation.h"
#include "vtkLight.h"
#include "vtkLineSource.h"
#include "vtkMultiBlockDataSet.h"
#include "vtkNew.h"
#include "vtkPlaneSource.h"
#include "vtkPolyDataMapper.h"
#include "vtkProp.h"
#include "vtkPropAssembly.h"
#include "vtkProperty.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkSlangShaderManager.h"
#include "vtkSmartPointer.h"
#include "vtkTestErrorObserver.h"
#include "vtkTesting.h"
#include "vtkTexture.h"
#include "vtkUniforms.h"
#include "vtkUnsignedCharArray.h"
#include "vtkWebGPURenderWindow.h"
#include "vtkWebGPUShaderProperty.h"

#include <algorithm>
#include <array>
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

const char* VanishHooks = R"(
module vanish_hooks;
import slangkit_hooks;
public struct Vanish : IShaderHooks {
  float cut;
  public override bool clip(inout FragmentContext f) { return cut < 0.5f; }
};
)";

const char* MaskHooks = R"(
module mask_hooks;
import slangkit_hooks;
public struct Mask : IShaderHooks {
  Texture2D mask;
  SamplerState maskSampler;
  public override bool clip(inout FragmentContext f) {
    return mask.SampleLevel(maskSampler, float2(0.5f), 0.f).r > 0.5f;
  }
};
)";

const char* PaintHooks = R"(
module paint_hooks;
import slangkit_hooks;
public struct RedOutput : IShaderHooks {
  public override void output(inout FragmentContext f) { f.color = float4(1.f, 0.f, 0.f, 1.f); }
};
// Gives the fragments an opacity of their own.
public struct HalfOpaque : IShaderHooks {
  public override void output(inout FragmentContext f) { f.color.a = 0.5f; }
};
public struct Red : IShaderHooks {
  public override void color(inout FragmentContext f) {
    f.diffuseColor = float3(1.f, 0.f, 0.f);
    f.ambientColor = float3(0.f);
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

// The color channels of the pixel that shows a position of the scene.
std::array<double, 3> ProbeColor(
  vtkRenderWindow* window, vtkRenderer* renderer, double x, double y, double z)
{
  const std::vector<unsigned char> pixels = ::Capture(window);
  renderer->SetWorldPoint(x, y, z, 1.0);
  renderer->WorldToDisplay();
  const double* display = renderer->GetDisplayPoint();
  const auto column = static_cast<std::size_t>(std::lround(display[0]));
  const auto row = static_cast<std::size_t>(std::lround(display[1]));
  const std::size_t i = 4 * (row * static_cast<std::size_t>(window->GetSize()[0]) + column);
  return { static_cast<double>(pixels[i]), static_cast<double>(pixels[i + 1]),
    static_cast<double>(pixels[i + 2]) };
}

// Mean of the color channels of the pixel that shows a position of the scene.
double Probe(vtkRenderWindow* window, vtkRenderer* renderer, double x, double y, double z)
{
  const std::array<double, 3> color = ::ProbeColor(window, renderer, x, y, z);
  return (color[0] + color[1] + color[2]) / 3.0;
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
    // A prop that receives no shadows does not need the hook, and keeps its Slang shading.
    vtkNew<vtkInformation> groundKeys;
    groundKeys->Set(vtkProp::SHADOW_RECEIVER(), 0);
    ground->SetPropertyKeys(groundKeys);
    groundProperty->SetSlangModule(PaintHooks);
    groundProperty->SetSlangSpecialization("IShaderHooks", "Red");
    const std::vector<unsigned char> painted = ::Capture(window);
    renderer->SetWorldPoint(1.5, 0.0, 0.0, 1.0);
    renderer->WorldToDisplay();
    const double* display = renderer->GetDisplayPoint();
    const std::size_t i = 4 *
      (static_cast<std::size_t>(std::lround(display[1])) * 300 +
        static_cast<std::size_t>(std::lround(display[0])));
    if (painted[i] < 3 * painted[i + 1] || painted[i] < 3 * painted[i + 2])
    {
      std::cerr << "A prop that receives no shadows lost its Slang shading: (" << int(painted[i])
                << ", " << int(painted[i + 1]) << ", " << int(painted[i + 2]) << ").\n";
      success = false;
    }
    // Nor does an unlit prop, which has no light to shadow.
    ground->SetPropertyKeys(nullptr);
    ground->GetProperty()->LightingOff();
    const std::vector<unsigned char> unlit = ::Capture(window);
    if (unlit[i] < 3 * unlit[i + 1] || unlit[i] < 3 * unlit[i + 2])
    {
      std::cerr << "An unlit prop lost its Slang shading: (" << int(unlit[i]) << ", "
                << int(unlit[i + 1]) << ", " << int(unlit[i + 2]) << ").\n";
      success = false;
    }
    ground->GetProperty()->LightingOn();
    groundProperty->RemoveAllSlangSpecializations();

    // Nor do thin lines without normals, which are not lit.
    vtkNew<vtkLineSource> lineSource;
    lineSource->SetPoint1(-1.8, 1.5, 0.01);
    lineSource->SetPoint2(1.8, 1.5, 0.01);
    vtkNew<vtkPolyDataMapper> lineMapper;
    lineMapper->SetInputConnection(lineSource->GetOutputPort());
    vtkNew<vtkActor> line;
    line->SetMapper(lineMapper);
    line->GetProperty()->SetLineWidth(4.0);
    renderer->AddActor(line);
    auto* lineProperty = vtkWebGPUShaderProperty::SafeDownCast(line->GetShaderProperty());
    lineProperty->UseSlangOn();
    lineProperty->SetSlangModule(PaintHooks);
    lineProperty->SetSlangSpecialization("IShaderHooks", "RedOutput");
    vtkNew<vtkTest::ErrorObserver> lineObserver;
    lineMapper->AddObserver(vtkCommand::WarningEvent, lineObserver);
    const std::vector<unsigned char> lines = ::Capture(window);
    renderer->SetWorldPoint(0.0, 1.5, 0.01, 1.0);
    renderer->WorldToDisplay();
    const double* onLine = renderer->GetDisplayPoint();
    const std::size_t j = 4 *
      (static_cast<std::size_t>(std::lround(onLine[1])) * 300 +
        static_cast<std::size_t>(std::lround(onLine[0])));
    if (lines[j] < 3 * lines[j + 1] || lines[j] < 3 * lines[j + 2] || lineObserver->GetWarning())
    {
      std::cerr << "Thin lines lost their Slang shading: (" << int(lines[j]) << ", "
                << int(lines[j + 1]) << ", " << int(lines[j + 2]) << ").\n";
      success = false;
    }
    renderer->RemoveActor(line);

    // A light after the first 64 casts no shadows, so the renderer draws none, and the props keep
    // their Slang programs.
    renderer->RemoveLight(light);
    std::vector<vtkSmartPointer<vtkLight>> dark;
    for (int k = 0; k < 64; ++k)
    {
      auto extra = vtkSmartPointer<vtkLight>::New();
      extra->SetLightTypeToHeadlight();
      extra->SetIntensity(0.0);
      renderer->AddLight(extra);
      dark.push_back(extra);
    }
    renderer->AddLight(light);
    vtkNew<vtkTest::ErrorObserver> manyObserver;
    vtkNew<vtkPlaneSource> otherPlane;
    otherPlane->SetOrigin(-2.0, -2.0, -0.5);
    otherPlane->SetPoint1(2.0, -2.0, -0.5);
    otherPlane->SetPoint2(-2.0, 2.0, -0.5);
    vtkNew<vtkPolyDataMapper> otherMapper;
    otherMapper->SetInputConnection(otherPlane->GetOutputPort());
    otherMapper->AddObserver(vtkCommand::WarningEvent, manyObserver);
    vtkNew<vtkActor> other;
    other->SetMapper(otherMapper);
    vtkWebGPUShaderProperty::SafeDownCast(other->GetShaderProperty())->UseSlangOn();
    renderer->AddActor(other);
    ::Capture(window);
    if (manyObserver->GetWarning())
    {
      std::cerr << "A light after the first 64 made a Slang prop fall back: "
                << manyObserver->GetWarningMessage() << "\n";
      success = false;
    }
    for (auto& extra : dark)
    {
      renderer->RemoveLight(extra);
    }

    // A composite prop with a translucent block casts the shadow of its opaque block and the
    // translucent shadow of the other, which a Slang receiver needs the hook for. With a key of 0,
    // it casts none, so it alone draws no shadows and the Slang prop keeps its shading. The mapper
    // warns once, so this is checked first.
    vtkNew<vtkCubeSource> opaqueBlock;
    opaqueBlock->SetCenter(0.0, 0.0, 1.0);
    opaqueBlock->Update();
    vtkNew<vtkCubeSource> translucentBlock;
    translucentBlock->SetCenter(1.0, 1.0, 1.0);
    translucentBlock->Update();
    vtkNew<vtkMultiBlockDataSet> blocks;
    blocks->SetBlock(0, opaqueBlock->GetOutput());
    blocks->SetBlock(1, translucentBlock->GetOutput());
    vtkNew<vtkCompositeDataDisplayAttributes> attributes;
    attributes->SetBlockOpacity(translucentBlock->GetOutput(), 0.5);
    vtkNew<vtkCompositePolyDataMapper> compositeMapper;
    compositeMapper->SetInputDataObject(blocks);
    compositeMapper->SetCompositeDataDisplayAttributes(attributes);
    vtkNew<vtkActor> composite;
    composite->SetMapper(compositeMapper);
    cube->VisibilityOff();
    vtkNew<vtkInformation> groundOccluder;
    groundOccluder->Set(vtkProp::SHADOW_OCCLUDER(), 0);
    ground->SetPropertyKeys(groundOccluder);
    other->SetPropertyKeys(groundOccluder);
    vtkNew<vtkInformation> compositeKeys;
    compositeKeys->Set(vtkProp::SHADOW_OCCLUDER(), 0);
    composite->SetPropertyKeys(compositeKeys);
    renderer->AddActor(composite);
    vtkNew<vtkTest::ErrorObserver> compositeObserver;
    otherMapper->AddObserver(vtkCommand::WarningEvent, compositeObserver);
    ::Capture(window);
    if (compositeObserver->GetWarning())
    {
      std::cerr << "A composite prop that casts no shadows made a Slang prop fall back: "
                << compositeObserver->GetWarningMessage() << "\n";
      success = false;
    }
    composite->SetPropertyKeys(nullptr);
    ::Capture(window);
    if (!compositeObserver->GetWarning() ||
      compositeObserver->GetWarningMessage().find("shadow() hook") == std::string::npos)
    {
      std::cerr << "A composite prop with a translucent block casts shadows, but the Slang prop "
                   "did not fall back to the WGSL shaders.\n";
      success = false;
    }
    renderer->RemoveActor(composite);
    ground->SetPropertyKeys(nullptr);
    other->SetPropertyKeys(nullptr);
    cube->VisibilityOn();
    renderer->RemoveActor(other);

    // The lit pipelines of the cube use the WGSL shaders, which have no hooks, and so do the
    // pipelines that draw it into the shadow maps: a clip() hook that would remove the cube
    // removes neither the cube nor its shadow.
    cubeProperty->SetSlangModule(VanishHooks);
    cubeProperty->SetSlangSpecialization("IShaderHooks", "Vanish");
    cubeProperty->GetFragmentCustomUniforms()->SetUniformf("hooks.cut", 1.0f);
    const double withoutHook = ::Probe(window, renderer, -0.9, 0.0, 0.0);
    if (withoutHook > 0.25 * lit)
    {
      std::cerr << "With the WGSL shaders, a cube that its clip() hook would remove lost its "
                   "shadow: "
                << withoutHook << " of " << lit << ".\n";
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

  // A translucent cube lets the light through, tinted by its color: the Slang programs draw its
  // shadow as the WGSL shaders do, where it is cast and where it is received. The light crosses
  // two faces of the red cube of opacity 0.5, which let 0.25 * (1, 0.25, 0.25) of it through.
  {
    cube->GetProperty()->SetColor(1.0, 0.0, 0.0);
    cube->GetProperty()->SetOpacity(0.5);
    groundProperty->UseSlangOff();
    cubeProperty->UseSlangOff();
    const std::vector<unsigned char> translucentWgsl = ::Capture(window);
    const std::array<double, 3> wgslColor = ::ProbeColor(window, renderer, -0.9, 0.0, 0.0);
    groundProperty->UseSlangOn();
    cubeProperty->UseSlangOn();
    const int translucentDifference = ::MaxDifference(::Capture(window), translucentWgsl);
    if (translucentDifference > 2)
    {
      std::cerr << "The Slang programs draw the shadow of a translucent cube that differs from "
                   "that of the WGSL shaders by "
                << translucentDifference << " levels.\n";
      success = false;
    }
    const std::array<double, 3> slangColor = ::ProbeColor(window, renderer, -0.9, 0.0, 0.0);
    for (const auto& color : { wgslColor, slangColor })
    {
      if (std::abs(color[0] - 0.25 * lit) > 0.05 * lit ||
        std::abs(color[1] - 0.0625 * lit) > 0.05 * lit ||
        std::abs(color[2] - 0.0625 * lit) > 0.05 * lit)
      {
        std::cerr << "The shadow of a red translucent cube is (" << color[0] << ", " << color[1]
                  << ", " << color[2] << ") instead of " << 0.25 * lit << " in red and "
                  << 0.0625 * lit << " in green and blue.\n";
        success = false;
      }
    }
    if (observer->GetWarning() || observer->GetError())
    {
      std::cerr << "The Slang programs with a translucent cube reported: "
                << observer->GetWarningMessage() << observer->GetErrorMessage() << "\n";
      success = false;
    }
    // A hook can give the fragments of a cube of opacity 0 an opacity, so the cube still casts
    // its shadow, when a module and a type alone ask for its Slang program too.
    cube->GetProperty()->SetOpacity(0.0);
    cubeProperty->UseSlangOff();
    cubeProperty->SetSlangModule(PaintHooks);
    cubeProperty->SetSlangSpecialization("IShaderHooks", "HalfOpaque");
    const std::array<double, 3> hookColor = ::ProbeColor(window, renderer, -0.9, 0.0, 0.0);
    if (std::abs(hookColor[0] - 0.25 * lit) > 0.05 * lit ||
      std::abs(hookColor[1] - 0.0625 * lit) > 0.05 * lit ||
      std::abs(hookColor[2] - 0.0625 * lit) > 0.05 * lit)
    {
      std::cerr << "The shadow of a red cube of opacity 0 that a hook makes translucent is ("
                << hookColor[0] << ", " << hookColor[1] << ", " << hookColor[2] << ") instead of "
                << 0.25 * lit << " in red and " << 0.0625 * lit << " in green and blue.\n";
      success = false;
    }
    if (observer->GetWarning() || observer->GetError())
    {
      std::cerr << "The Slang program of a cube of opacity 0 reported: "
                << observer->GetWarningMessage() << observer->GetErrorMessage() << "\n";
      success = false;
    }
    cubeProperty->RemoveAllSlangSpecializations();
    cubeProperty->SetSlangModule(nullptr);
    cubeProperty->UseSlangOn();
    cube->GetProperty()->SetColor(1.0, 1.0, 1.0);
    cube->GetProperty()->SetOpacity(1.0);
  }

  // A prop that receives no shadows keeps its Slang shading and gets no shadow, whatever the
  // SlangKit library: its shaders do not look the shadow maps up.
  vtkNew<vtkInformation> groundKeys;
  groundKeys->Set(vtkProp::SHADOW_RECEIVER(), 0);
  ground->SetPropertyKeys(groundKeys);
  if (std::abs(::Probe(window, renderer, -0.9, 0.0, 0.0) - lit) > 3.0)
  {
    std::cerr << "A plane that receives no shadows is shadowed by the Slang program.\n";
    success = false;
  }
  ground->SetPropertyKeys(nullptr);
  if (::Probe(window, renderer, -0.9, 0.0, 0.0) > 0.25 * lit)
  {
    std::cerr << "The plane does not receive shadows again.\n";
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

  // The shadow maps are drawn with the Slang programs of the occluders: a uniform that clips the
  // cube away removes its shadow too.
  groundProperty->RemoveAllSlangSpecializations();
  cubeProperty->SetSlangModule(VanishHooks);
  cubeProperty->SetSlangSpecialization("IShaderHooks", "Vanish");
  cubeProperty->GetFragmentCustomUniforms()->SetUniformf("hooks.cut", 0.0f);
  if (::Probe(window, renderer, -0.9, 0.0, 0.0) > 0.25 * lit)
  {
    std::cerr << "The cube with a clip() hook that keeps it casts no shadow.\n";
    success = false;
  }
  cubeProperty->GetFragmentCustomUniforms()->SetUniformf("hooks.cut", 1.0f);
  ::Capture(window);
  if (std::abs(::Probe(window, renderer, -0.9, 0.0, 0.0) - lit) > 3.0)
  {
    std::cerr << "A cube that its clip() hook removes still casts its shadow: "
              << ::Probe(window, renderer, -0.9, 0.0, 0.0) << " of " << lit << ".\n";
    success = false;
  }

  // So does a texture of the hook: its texel decides whether the cube is drawn.
  vtkNew<vtkImageData> mask;
  mask->SetDimensions(2, 2, 1);
  mask->AllocateScalars(VTK_UNSIGNED_CHAR, 1);
  auto* texel = static_cast<unsigned char*>(mask->GetScalarPointer());
  auto fill = [&](unsigned char value)
  {
    std::fill(texel, texel + 4, value);
    mask->Modified();
  };
  fill(255);
  vtkNew<vtkTexture> maskTexture;
  maskTexture->SetInputData(mask);
  cubeProperty->SetSlangModule(MaskHooks);
  cubeProperty->SetSlangSpecialization("IShaderHooks", "Mask");
  cubeProperty->GetFragmentCustomUniforms()->RemoveAllUniforms();
  cubeProperty->SetSlangTexture("hooks.mask", maskTexture);
  if (::Probe(window, renderer, -0.9, 0.0, 0.0) > 0.25 * lit)
  {
    std::cerr << "The cube with a white mask casts no shadow.\n";
    success = false;
  }
  fill(0);
  ::Capture(window);
  if (std::abs(::Probe(window, renderer, -0.9, 0.0, 0.0) - lit) > 3.0)
  {
    std::cerr << "A cube that its black mask removes still casts its shadow: "
              << ::Probe(window, renderer, -0.9, 0.0, 0.0) << " of " << lit << ".\n";
    success = false;
  }
  fill(255);
  ::Capture(window);
  if (::Probe(window, renderer, -0.9, 0.0, 0.0) > 0.25 * lit)
  {
    std::cerr << "The cube with a white mask again casts no shadow.\n";
    success = false;
  }

  // The mapper of an image slice draws it with the shader property of the slice, in an assembly
  // too: a clip() hook that removes the image removes its shadow, whether it comes with another
  // property, unmodified since the maps were drawn, or with a uniform modified in place. The image
  // floats at z = 2 over the center of the plane, which it shadows around x = -1, with the cube
  // hidden.
  cube->VisibilityOff();
  vtkNew<vtkImageData> sliceImage;
  sliceImage->SetDimensions(11, 11, 1);
  sliceImage->SetSpacing(0.1, 0.1, 1.0);
  sliceImage->SetOrigin(-0.5, -0.5, 2.0);
  sliceImage->AllocateScalars(VTK_UNSIGNED_CHAR, 1);
  std::fill_n(static_cast<unsigned char*>(sliceImage->GetScalarPointer()), 121, 255);
  vtkNew<vtkImageActor> slice;
  slice->SetInputData(sliceImage);
  for (const bool propAssembly : { false, true })
  {
    const std::string group = propAssembly ? "vtkPropAssembly" : "vtkAssembly";
    vtkSmartPointer<vtkProp> assembly;
    if (propAssembly)
    {
      auto props = vtkSmartPointer<vtkPropAssembly>::New();
      props->AddPart(slice);
      assembly = props;
    }
    else
    {
      auto parts = vtkSmartPointer<vtkAssembly>::New();
      parts->AddPart(slice);
      assembly = parts;
    }
    vtkNew<vtkWebGPUShaderProperty> vanish;
    vanish->UseSlangOn();
    vanish->SetSlangModule(VanishHooks);
    vanish->SetSlangSpecialization("IShaderHooks", "Vanish");
    vanish->GetFragmentCustomUniforms()->SetUniformf("hooks.cut", 1.0f);
    slice->SetShaderProperty(nullptr);
    renderer->AddViewProp(assembly);
    if (::Probe(window, renderer, -1.0, 0.0, 0.0) > 0.25 * lit)
    {
      std::cerr << "An image in a " << group << " casts no shadow.\n";
      success = false;
    }
    slice->SetShaderProperty(vanish);
    if (std::abs(::Probe(window, renderer, -1.0, 0.0, 0.0) - lit) > 3.0)
    {
      std::cerr << "An image in a " << group
                << " that the clip() hook of its other shader property "
                << "removes still casts its shadow: " << ::Probe(window, renderer, -1.0, 0.0, 0.0)
                << " of " << lit << ".\n";
      success = false;
    }
    vanish->GetFragmentCustomUniforms()->SetUniformf("hooks.cut", 0.0f);
    if (::Probe(window, renderer, -1.0, 0.0, 0.0) > 0.25 * lit)
    {
      std::cerr << "An image in a " << group << " that its clip() hook keeps again casts no "
                << "shadow.\n";
      success = false;
    }
    renderer->RemoveViewProp(assembly);
  }
  cube->VisibilityOn();

  // The texels of opacity 0 of a texture that vtkTexture::IsTranslucent() finds opaque, without
  // interpolation, cut holes in the shadow of a quad that floats at z = 2, as with the WGSL
  // shaders: the left half, transparent, would shadow the plane around x = -1.25, and the right
  // half, opaque, shadows it around x = -0.75.
  vtkNew<vtkPlaneSource> quadSource;
  quadSource->SetOrigin(-0.5, -0.5, 2.0);
  quadSource->SetPoint1(0.5, -0.5, 2.0);
  quadSource->SetPoint2(-0.5, 0.5, 2.0);
  vtkNew<vtkImageData> cutoutImage;
  cutoutImage->SetDimensions(2, 2, 1);
  cutoutImage->AllocateScalars(VTK_UNSIGNED_CHAR, 4);
  const unsigned char rgba[16] = { 255, 255, 255, 0, 255, 255, 255, 255, 255, 255, 255, 0, 255, 255,
    255, 255 };
  std::copy_n(rgba, 16, static_cast<unsigned char*>(cutoutImage->GetScalarPointer()));
  vtkNew<vtkTexture> cutout;
  cutout->SetInputData(cutoutImage);
  cutout->InterpolateOff();
  vtkNew<vtkPolyDataMapper> quadMapper;
  quadMapper->SetInputConnection(quadSource->GetOutputPort());
  vtkNew<vtkActor> quad;
  quad->SetMapper(quadMapper);
  quad->SetTexture(cutout);
  vtkWebGPUShaderProperty::SafeDownCast(quad->GetShaderProperty())->UseSlangOn();
  cube->VisibilityOff();
  renderer->AddActor(quad);
  const double underHole = ::Probe(window, renderer, -1.25, 0.0, 0.0);
  const double underQuad = ::Probe(window, renderer, -0.75, 0.0, 0.0);
  if (std::abs(underHole - lit) > 3.0 || underQuad > 0.25 * lit)
  {
    std::cerr << "A quad with a cutout texture: the plane is " << underHole
              << " under its transparent half and " << underQuad << " under its opaque half, for "
              << lit << " without shadows.\n";
    success = false;
  }
  return success ? EXIT_SUCCESS : EXIT_FAILURE;
}
