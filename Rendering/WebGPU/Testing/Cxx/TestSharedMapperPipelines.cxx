// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

// Two actors that share one vtkPolyDataMapper must render exactly as they do
// with a mapper each, whatever pipelines the second actor needs and whether it
// needs them from the first frame or only after a change. Actors that share a
// vtkCompositePolyDataMapper must be drawn from the first frame they are visible in.

#include "vtkActor.h"
#include "vtkCamera.h"
#include "vtkCompositePolyDataMapper.h"
#include "vtkLogger.h"
#include "vtkMultiBlockDataSet.h"
#include "vtkNew.h"
#include "vtkPolyDataMapper.h"
#include "vtkProperty.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkSmartPointer.h"
#include "vtkSphereSource.h"
#include "vtkTypeUInt32Array.h"
#include "vtkUnsignedCharArray.h"
#include "vtkWebGPURenderWindow.h"
#include "vtkWebGPURenderer.h"

#include <cstdlib>
#include <functional>
#include <string>
#include <vector>

namespace
{
constexpr int Width = 320;
constexpr int Height = 160;

struct Frame
{
  std::vector<unsigned char> Colors;
  std::vector<vtkTypeUInt32> Ids;
};

struct Scenario
{
  const char* Name;
  // Add the second actor to the renderer before the first one.
  bool Reversed;
  // Applied to the second actor before the first frame and before the second one.
  std::function<void(vtkProperty*)> Initial;
  std::function<void(vtkProperty*)> Change;
};

struct Scene
{
  vtkNew<vtkRenderWindow> Window;
  vtkNew<vtkRenderer> Renderer;
  vtkNew<vtkActor> First;
  vtkNew<vtkActor> Second;
  std::vector<vtkSmartPointer<vtkPolyDataMapper>> Mappers;

  Scene(vtkSphereSource* source, bool sharedMapper, bool reversed, bool useBundles)
  {
    for (vtkActor* actor : { this->First.Get(), this->Second.Get() })
    {
      if (this->Mappers.empty() || !sharedMapper)
      {
        auto mapper = vtkSmartPointer<vtkPolyDataMapper>::New();
        mapper->SetInputConnection(source->GetOutputPort());
        this->Mappers.emplace_back(mapper);
      }
      actor->SetMapper(this->Mappers.back());
      actor->GetProperty()->SetColor(0.9, 0.6, 0.2);
      actor->GetProperty()->SetEdgeColor(0.1, 0.2, 0.9);
      actor->GetProperty()->SetVertexColor(1.0, 1.0, 1.0);
    }
    this->First->SetPosition(-1.1, 0.0, 0.0);
    this->Second->SetPosition(1.1, 0.0, 0.0);
    if (auto* renderer = vtkWebGPURenderer::SafeDownCast(this->Renderer))
    {
      renderer->SetUseRenderBundles(useBundles);
      renderer->UseDeepFramebufferTransparencyOff();
    }
    this->Renderer->AddActor(reversed ? this->Second : this->First);
    this->Renderer->AddActor(reversed ? this->First : this->Second);
    this->Window->SetSize(Width, Height);
    this->Window->SetMultiSamples(0);
    this->Window->SetShowWindow(false);
    this->Window->SetUseOffScreenBuffers(true);
    this->Window->AddRenderer(this->Renderer);
    auto* camera = this->Renderer->GetActiveCamera();
    camera->SetPosition(0.0, 0.0, 10.0);
    camera->SetFocalPoint(0.0, 0.0, 0.0);
    camera->ParallelProjectionOn();
    camera->SetParallelScale(1.0);
    camera->SetClippingRange(1.0, 20.0);
  }

  Frame Render()
  {
    this->Window->Render();
    auto* window = vtkWebGPURenderWindow::SafeDownCast(this->Window);
    vtkNew<vtkUnsignedCharArray> colors;
    vtkNew<vtkTypeUInt32Array> ids;
    window->GetRGBACharPixelData(0, 0, Width - 1, Height - 1, 0, colors, 0);
    window->GetIdsData(0, 0, Width - 1, Height - 1, ids);
    return { { colors->GetPointer(0), colors->GetPointer(0) + colors->GetNumberOfValues() },
      { ids->GetPointer(0), ids->GetPointer(0) + ids->GetNumberOfValues() } };
  }
};

bool Compare(const Frame& shared, const Frame& separate, const std::string& label)
{
  std::size_t colors = 0;
  std::size_t ids = 0;
  for (std::size_t i = 0; i < shared.Colors.size() && i < separate.Colors.size(); ++i)
  {
    colors += shared.Colors[i] != separate.Colors[i];
  }
  for (std::size_t i = 0; i < shared.Ids.size() && i < separate.Ids.size(); ++i)
  {
    ids += shared.Ids[i] != separate.Ids[i];
  }
  if (colors || ids || shared.Colors.size() != separate.Colors.size() ||
    shared.Ids.size() != separate.Ids.size())
  {
    vtkLog(ERROR, << label << ": a shared mapper rendered " << colors << " color values and " << ids
                  << " ID values differently from a mapper per actor");
    return false;
  }
  return true;
}

// Renders the three frames of a scenario. The window is destroyed before the next one is
// created: in a browser, every window draws to the same canvas.
bool RenderFrames(vtkSphereSource* source, const Scenario& scenario, bool sharedMapper,
  bool useBundles, std::vector<Frame>& frames)
{
  Scene scene(source, sharedMapper, scenario.Reversed, useBundles);
  if (!vtkWebGPURenderWindow::SafeDownCast(scene.Window))
  {
    vtkLog(ERROR, "This test requires the WebGPU rendering backend");
    return false;
  }
  if (scenario.Initial)
  {
    scenario.Initial(scene.Second->GetProperty());
  }
  frames.emplace_back(scene.Render());
  if (scenario.Change)
  {
    scenario.Change(scene.Second->GetProperty());
  }
  frames.emplace_back(scene.Render());
  frames.emplace_back(scene.Render());
  return true;
}

bool Run(vtkSphereSource* source, const Scenario& scenario, bool useBundles)
{
  std::vector<Frame> shared;
  std::vector<Frame> separate;
  if (!RenderFrames(source, scenario, true, useBundles, shared) ||
    !RenderFrames(source, scenario, false, useBundles, separate))
  {
    return false;
  }
  const std::string label =
    std::string(scenario.Name) + (useBundles ? " with render bundles" : " without render bundles");
  const char* frameNames[] = { ", first frame", ", first frame after the change",
    ", second frame after the change" };
  bool ok = true;
  for (std::size_t i = 0; i < shared.size(); ++i)
  {
    ok &= Compare(shared[i], separate[i], label + frameNames[i]);
  }
  return ok;
}

// The buffers of a composite mapper are synchronized by one of the actors that share it.
// Here that is the translucent actor, which comes after an opaque one that needs the same
// line topology. Nothing has built this topology yet, because only a surface was drawn.
bool RunCompositeWireframes(vtkSphereSource* source, bool useBundles)
{
  source->Update();
  vtkNew<vtkMultiBlockDataSet> blocks;
  blocks->SetBlock(0, source->GetOutput());
  vtkNew<vtkCompositePolyDataMapper> mapper;
  mapper->SetInputDataObject(blocks);
  vtkNew<vtkActor> surface;
  vtkNew<vtkActor> opaque;
  vtkNew<vtkActor> translucent;
  vtkNew<vtkRenderer> renderer;
  for (vtkActor* actor : { surface.Get(), opaque.Get(), translucent.Get() })
  {
    actor->SetMapper(mapper);
    actor->GetProperty()->LightingOff();
    renderer->AddActor(actor);
  }
  opaque->SetPosition(-1.1, 0.0, 0.0);
  opaque->GetProperty()->SetRepresentationToWireframe();
  opaque->VisibilityOff();
  translucent->SetPosition(1.1, 0.0, 0.0);
  translucent->GetProperty()->SetRepresentationToWireframe();
  translucent->GetProperty()->SetOpacity(0.5);
  translucent->VisibilityOff();
  if (auto* wgpuRenderer = vtkWebGPURenderer::SafeDownCast(renderer))
  {
    wgpuRenderer->SetUseRenderBundles(useBundles);
  }
  vtkNew<vtkRenderWindow> window;
  window->SetSize(Width, Height);
  window->SetMultiSamples(0);
  window->SetShowWindow(false);
  window->SetUseOffScreenBuffers(true);
  window->AddRenderer(renderer);
  auto* camera = renderer->GetActiveCamera();
  camera->SetPosition(0.0, 0.0, 10.0);
  camera->SetFocalPoint(0.0, 0.0, 0.0);
  camera->ParallelProjectionOn();
  camera->SetParallelScale(1.0);
  camera->SetClippingRange(1.0, 20.0);
  window->Render();

  surface->VisibilityOff();
  opaque->VisibilityOn();
  translucent->VisibilityOn();
  // Counts the pixels that the opaque wireframe covers in the left half of the image.
  const auto countOpaquePixels = [&]()
  {
    window->Render();
    vtkNew<vtkUnsignedCharArray> colors;
    window->GetRGBACharPixelData(0, 0, Width / 2 - 1, Height - 1, 0, colors, 0);
    vtkIdType count = 0;
    for (vtkIdType i = 0; i < colors->GetNumberOfTuples(); ++i)
    {
      count += colors->GetTypedComponent(i, 0) > 128;
    }
    return count;
  };
  const vtkIdType first = countOpaquePixels();
  const vtkIdType second = countOpaquePixels();
  if (first == 0 || first != second)
  {
    vtkLog(ERROR, << "An opaque wireframe that shares a composite mapper covered " << first
                  << " pixels in its first frame and " << second << " in the next one"
                  << (useBundles ? " with render bundles" : " without render bundles"));
    return false;
  }
  return true;
}
}

int TestSharedMapperPipelines(int, char*[])
{
  vtkNew<vtkSphereSource> source;
  source->SetThetaResolution(24);
  source->SetPhiResolution(12);

  const auto wireframe = [](vtkProperty* property) { property->SetRepresentationToWireframe(); };
  const auto points = [](vtkProperty* property)
  {
    property->SetRepresentationToPoints();
    property->SetPointSize(4.0);
  };
  const auto vertices = [](vtkProperty* property)
  {
    property->VertexVisibilityOn();
    property->SetPointSize(3.0);
  };
  const auto edges = [](vtkProperty* property) { property->EdgeVisibilityOn(); };
  const auto pbr = [](vtkProperty* property)
  {
    property->SetInterpolationToPBR();
    property->SetMetallic(0.6);
    property->SetRoughness(0.3);
  };

  const Scenario scenarios[] = {
    { "wireframe from the first frame", false, wireframe, nullptr },
    { "wireframe added before the surface", true, wireframe, nullptr },
    { "switch to wireframe", false, nullptr, wireframe },
    { "switch to points", false, nullptr, points },
    { "show vertices", false, nullptr, vertices },
    { "show edges", false, nullptr, edges },
    { "physically based shading", false, pbr, nullptr },
    { "switch to physically based shading", false, nullptr, pbr },
  };
  bool ok = true;
  for (const auto& scenario : scenarios)
  {
    for (bool useBundles : { false, true })
    {
      ok &= Run(source, scenario, useBundles);
    }
  }
  for (bool useBundles : { false, true })
  {
    ok &= RunCompositeWireframes(source, useBundles);
  }
  return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}
