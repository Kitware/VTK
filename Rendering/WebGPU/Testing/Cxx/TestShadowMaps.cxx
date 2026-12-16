// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
// Checks the shadow maps of the WebGPU renderer where they meet the rest of the backend: physically
// based shading, occluders that the camera does not see, render bundles, the resolution of the
// maps, several lights, a render pass, hardware selection, a resized window, assemblies, volumes,
// compute point clouds, images, shaped points, mappers that the maps do not know, translucent
// props and compute pipelines.

#include "vtkAbstractVolumeMapper.h"
#include "vtkActor.h"
#include "vtkAssembly.h"
#include "vtkCamera.h"
#include "vtkCameraPass.h"
#include "vtkCellArray.h"
#include "vtkCompositeDataDisplayAttributes.h"
#include "vtkCompositePolyDataMapper.h"
#include "vtkCubeSource.h"
#include "vtkCullerCollection.h"
#include "vtkGlyph3DMapper.h"
#include "vtkHardwareSelector.h"
#include "vtkImageActor.h"
#include "vtkImageData.h"
#include "vtkImageProperty.h"
#include "vtkInformation.h"
#include "vtkLight.h"
#include "vtkLightCollection.h"
#include "vtkLightsPass.h"
#include "vtkLookupTable.h"
#include "vtkMapper.h"
#include "vtkMatrix4x4.h"
#include "vtkMultiBlockDataSet.h"
#include "vtkNew.h"
#include "vtkObjectFactory.h"
#include "vtkOpaquePass.h"
#include "vtkPassThrough.h"
#include "vtkPlane.h"
#include "vtkPlaneSource.h"
#include "vtkPointData.h"
#include "vtkPoints.h"
#include "vtkPolyData.h"
#include "vtkPolyDataMapper.h"
#include "vtkProp.h"
#include "vtkPropAssembly.h"
#include "vtkProperty.h"
#include "vtkRenderPassCollection.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkSelection.h"
#include "vtkSequencePass.h"
#include "vtkShadowMapBakerPass.h"
#include "vtkShadowMapPass.h"
#include "vtkSmartPointer.h"
#include "vtkTexture.h"
#include "vtkToneMappingPass.h"
#include "vtkTransform.h"
#include "vtkUnsignedCharArray.h"
#include "vtkVolume.h"
#include "vtkWeakPointer.h"
#include "vtkWebGPUActor.h"
#include "vtkWebGPUComputeOcclusionCuller.h"
#include "vtkWebGPUComputePass.h"
#include "vtkWebGPUComputePipeline.h"
#include "vtkWebGPUComputePointCloudMapper.h"
#include "vtkWebGPUComputeRenderBuffer.h"
#include "vtkWebGPUPolyDataMapper.h"
#include "vtkWebGPURenderPipelineCache.h"
#include "vtkWebGPURenderWindow.h"
#include "vtkWebGPURenderer.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

namespace
{
// Mean of the color channels, from 0 to 255, of the pixel that shows a position of the scene, in a
// new frame, or in the last one.
double Probe(
  vtkRenderWindow* window, vtkRenderer* renderer, double x, double y, double z, bool render = true)
{
  if (render)
  {
    window->Render();
  }
  renderer->SetWorldPoint(x, y, z, 1.0);
  renderer->WorldToDisplay();
  const double* display = renderer->GetDisplayPoint();
  const int column = static_cast<int>(std::lround(display[0]));
  const int row = static_cast<int>(std::lround(display[1]));
  vtkNew<vtkUnsignedCharArray> pixel;
  window->GetRGBACharPixelData(column, row, column, row, 0, pixel);
  return (pixel->GetValue(0) + pixel->GetValue(1) + pixel->GetValue(2)) / 3.0;
}

// The color channels, from 0 to 255, of the pixel that shows a position of the scene, in the last
// frame.
std::array<double, 3> ProbeColor(
  vtkRenderWindow* window, vtkRenderer* renderer, double x, double y, double z)
{
  renderer->SetWorldPoint(x, y, z, 1.0);
  renderer->WorldToDisplay();
  const double* display = renderer->GetDisplayPoint();
  const int column = static_cast<int>(std::lround(display[0]));
  const int row = static_cast<int>(std::lround(display[1]));
  vtkNew<vtkUnsignedCharArray> pixel;
  window->GetRGBACharPixelData(column, row, column, row, 0, pixel);
  return { static_cast<double>(pixel->GetValue(0)), static_cast<double>(pixel->GetValue(1)),
    static_cast<double>(pixel->GetValue(2)) };
}

// A volume mapper that draws nothing, far away. A volume has the opaque geometry of a vtkProp, but
// it draws no depth with it.
class FarVolumeMapper : public vtkAbstractVolumeMapper
{
public:
  static FarVolumeMapper* New();
  vtkTypeMacro(FarVolumeMapper, vtkAbstractVolumeMapper);
  void Render(vtkRenderer*, vtkVolume*) override {}
  using vtkAbstractVolumeMapper::GetBounds;
  double* GetBounds() override { return this->FarBounds.data(); }

protected:
  int FillInputPortInformation(int port, vtkInformation* info) override
  {
    this->Superclass::FillInputPortInformation(port, info);
    info->Set(vtkAlgorithm::INPUT_IS_OPTIONAL(), 1);
    return 1;
  }

private:
  std::array<double, 6> FarBounds = { 1199.5, 1200.5, -0.5, 0.5, 0.5, 1.5 };
};
vtkStandardNewMacro(FarVolumeMapper);

// A mapper that the shadow maps do not know, which draws its input with a polydata mapper.
class DelegatingMapper : public vtkMapper
{
public:
  static DelegatingMapper* New();
  vtkTypeMacro(DelegatingMapper, vtkMapper);
  void Render(vtkRenderer* renderer, vtkActor* actor) override
  {
    this->Delegate->Render(renderer, actor);
  }
  using vtkMapper::GetBounds;
  double* GetBounds() override { return this->Delegate->GetBounds(); }
  void ReleaseGraphicsResources(vtkWindow* window) override
  {
    this->Delegate->ReleaseGraphicsResources(window);
  }
  vtkNew<vtkPolyDataMapper> Delegate;

protected:
  int FillInputPortInformation(int port, vtkInformation* info) override
  {
    this->Superclass::FillInputPortInformation(port, info);
    info->Set(vtkAlgorithm::INPUT_IS_OPTIONAL(), 1);
    return 1;
  }
};
vtkStandardNewMacro(DelegatingMapper);

// A subclass of the polydata mapper whose shaders discard every fragment: its prop casts no
// shadow, as it draws nothing.
class DiscardingMapper : public vtkWebGPUPolyDataMapper
{
public:
  static DiscardingMapper* New();
  vtkTypeMacro(DiscardingMapper, vtkWebGPUPolyDataMapper);

protected:
  void ReplaceFragmentShaderClippingPlanes(GraphicsPipelineType pipelineType,
    vtkWebGPURenderer* renderer, vtkWebGPUActor* actor, std::string& fss) override
  {
    this->Superclass::ReplaceFragmentShaderClippingPlanes(pipelineType, renderer, actor, fss);
    vtkWebGPURenderPipelineCache::Substitute(fss, "//VTK::ClippingPlanes::Impl", "discard;", true);
  }
};
vtkStandardNewMacro(DiscardingMapper);

// A subclass of the polydata mapper whose shader replacements depend on one another: the end of
// its fragment shader reads a variable that its colors declare.
class DependentMapper : public vtkWebGPUPolyDataMapper
{
public:
  static DependentMapper* New();
  vtkTypeMacro(DependentMapper, vtkWebGPUPolyDataMapper);

protected:
  void ReplaceFragmentShaderColors(GraphicsPipelineType pipelineType, vtkWebGPURenderer* renderer,
    vtkWebGPUActor* actor, std::string& fss) override
  {
    vtkWebGPURenderPipelineCache::Substitute(
      fss, "//VTK::Colors::Impl", "let custom_alpha = 1.0;\n  //VTK::Colors::Impl", false);
    this->Superclass::ReplaceFragmentShaderColors(pipelineType, renderer, actor, fss);
  }
  void ReplaceFragmentShaderMainEnd(GraphicsPipelineType pipelineType, vtkWebGPURenderer* renderer,
    vtkWebGPUActor* actor, std::string& fss) override
  {
    vtkWebGPURenderPipelineCache::Substitute(fss, "//VTK::FragmentMain::End",
      "if (custom_alpha < 0.5) { discard; }\n//VTK::FragmentMain::End", false);
    this->Superclass::ReplaceFragmentShaderMainEnd(pipelineType, renderer, actor, fss);
  }
};
vtkStandardNewMacro(DependentMapper);

// An actor that counts how often it draws its opaque geometry: as many times in each frame, and
// once more for each shadow map that is drawn.
class CountingActor : public vtkWebGPUActor
{
public:
  static CountingActor* New();
  vtkTypeMacro(CountingActor, vtkWebGPUActor);
  int RenderOpaqueGeometry(vtkViewport* viewport) override
  {
    ++this->Draws;
    return this->Superclass::RenderOpaqueGeometry(viewport);
  }
  int Draws = 0;
};
vtkStandardNewMacro(CountingActor);

// A translucent 2x2 image, far away along x.
vtkSmartPointer<vtkImageActor> MakeFarImage()
{
  vtkNew<vtkImageData> data;
  data->SetDimensions(2, 2, 1);
  data->SetOrigin(1199.5, -0.5, 1.0);
  data->AllocateScalars(VTK_UNSIGNED_CHAR, 1);
  std::fill_n(static_cast<unsigned char*>(data->GetScalarPointer()), 4, 200);
  auto image = vtkSmartPointer<vtkImageActor>::New();
  image->SetInputData(data);
  image->GetProperty()->SetOpacity(0.5);
  return image;
}

// Moves the points of the cube by 1.2 along y and back, in turns: up in the first dispatch, down in
// the second, and so on.
const char* MoveCubeShader = R"(
struct RenderBufferInfos
{
  floatCountOffset: u32,
  elementCount: u32
};
@group(0) @binding(0) var<storage, read_write> positions: array<f32>;
@group(0) @binding(1) var<uniform> infos: RenderBufferInfos;

@compute @workgroup_size(32, 1, 1)
fn moveCube(@builtin(global_invocation_id) id: vec3<u32>)
{
  if (id.x >= infos.elementCount)
  {
    return;
  }
  let y = infos.floatCountOffset + id.x * 3u + 1u;
  if (positions[y] < 0.6)
  {
    positions[y] = positions[y] + 1.2;
  }
  else
  {
    positions[y] = positions[y] - 1.2;
  }
}
)";
}

namespace
{
// The occlusion culler runs a compute pipeline in every frame, which moves nothing that casts
// shadows: the maps are not drawn again when only the camera moves. It has a window of its own,
// whose renderer keeps the pipeline.
bool CheckOcclusionCuller()
{
  vtkNew<vtkRenderWindow> window;
  window->SetSize(300, 300);
  window->SetMultiSamples(0);
  // The culler uses the device of the window.
  window->Initialize();
  vtkNew<vtkRenderer> renderer;
  window->AddRenderer(renderer);
  renderer->GetCullers()->RemoveAllItems();
  vtkNew<vtkWebGPUComputeOcclusionCuller> culler;
  culler->SetRenderWindow(vtkWebGPURenderWindow::SafeDownCast(window));
  renderer->GetCullers()->AddItem(culler);
  // Render bundles replay the props they recorded, which leaves nothing to cull.
  vtkWebGPURenderer::SafeDownCast(renderer)->UseRenderBundlesOff();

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
  vtkNew<CountingActor> cube;
  cube->SetMapper(cubeMapper);
  vtkNew<vtkLight> light;
  light->SetPosition(1.0, 0.0, 2.0);
  light->SetFocalPoint(0.0, 0.0, 0.0);
  renderer->AddActor(ground);
  renderer->AddActor(cube);
  renderer->AddLight(light);
  renderer->UseShadowsOn();
  vtkCamera* camera = renderer->GetActiveCamera();
  camera->SetPosition(-6.0, 6.0, 8.0);
  camera->SetFocalPoint(0.0, 0.0, 0.0);
  camera->SetViewUp(0.0, 0.0, 1.0);
  renderer->ResetCameraClippingRange();
  window->Render();

  auto drawsInFrame = [&](bool redrawMaps)
  {
    camera->Azimuth(2.0);
    if (redrawMaps)
    {
      renderer->GetLights()->Modified();
    }
    const int before = cube->Draws;
    window->Render();
    return cube->Draws - before;
  };
  auto checkCameraOnly = [&](const std::string& name)
  {
    drawsInFrame(false);
    const int moved = drawsInFrame(false);
    const int redrawn = drawsInFrame(true);
    if (redrawn <= moved)
    {
      std::cerr << name << ", the maps are drawn again when only the camera moves (" << moved
                << " draws, " << redrawn << " when the light is modified)." << std::endl;
      return false;
    }
    return true;
  };
  bool success = checkCameraOnly("With the occlusion culler");

  // Nor are they once a pipeline that moved the cube releases its passes, though the application
  // keeps its render buffer and the passes of the culler still run.
  auto* wgpuCubeMapper = vtkWebGPUPolyDataMapper::SafeDownCast(cubeMapper);
  vtkSmartPointer<vtkWebGPUComputeRenderBuffer> positions =
    wgpuCubeMapper->AcquirePointAttributeComputeRenderBuffer(
      vtkWebGPUPolyDataMapper::PointDataAttributes::POINT_POSITIONS, 0, 0, 0, 1);
  vtkNew<vtkWebGPUComputePipeline> movePipeline;
  vtkSmartPointer<vtkWebGPUComputePass> movePass = movePipeline->CreateComputePass();
  movePass->SetShaderSource(::MoveCubeShader);
  movePass->SetShaderEntryPoint("moveCube");
  movePass->AddRenderBuffer(positions);
  movePass->SetWorkgroups(1, 1, 1);
  vtkWebGPURenderer::SafeDownCast(renderer)->AddPreRenderComputePipeline(movePipeline);
  window->Render();
  movePipeline->ReleaseResources();
  success =
    checkCameraOnly("With the occlusion culler and a compute pipeline that released its passes") &&
    success;
  return success;
}
}

int TestShadowMaps(int, char*[])
{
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
  auto* wgpuRenderer = vtkWebGPURenderer::SafeDownCast(renderer);
  if (wgpuRenderer == nullptr)
  {
    std::cerr << "This test needs the WebGPU rendering backend." << std::endl;
    return EXIT_FAILURE;
  }
  renderer->AddActor(ground);
  renderer->AddActor(cube);
  renderer->AddLight(light);
  vtkNew<vtkRenderWindow> window;
  window->SetSize(300, 300);
  window->SetMultiSamples(0);
  window->AddRenderer(renderer);

  vtkCamera* camera = renderer->GetActiveCamera();
  camera->ParallelProjectionOn();
  camera->SetPosition(0.0, 0.0, 10.0);
  camera->SetFocalPoint(0.0, 0.0, 0.0);
  camera->SetViewUp(0.0, 1.0, 0.0);
  camera->SetParallelScale(2.0);
  camera->SetClippingRange(1.0, 20.0);

  bool success = true;
  auto shadowed = [&]() { return ::Probe(window, renderer, -0.9, 0.0, 0.0); };
  auto unshadowed = [&](double x = 1.5) { return ::Probe(window, renderer, x, 0.0, 0.0); };
  // The shadow starts at x = -1.25: the plane is lit at x = 1.5, and at x = -1.35.
  auto check = [&](const std::string& name, double lit, double litX = 1.5)
  {
    const double inShadow = shadowed();
    const double outside = unshadowed(litX);
    if (inShadow > 0.25 * lit || std::abs(outside - lit) > 3.0)
    {
      std::cerr << name << ": " << inShadow << " in the shadow and " << outside
                << " outside of it, for " << lit << " without shadows." << std::endl;
      success = false;
    }
  };

  // Whether the renderer draws shadows, as its baker in a chain of render passes reports it.
  auto bakerReportsShadows = [&]()
  {
    vtkNew<vtkShadowMapBakerPass> baker;
    vtkNew<vtkShadowMapPass> shadowPass;
    shadowPass->SetShadowMapBakerPass(baker);
    vtkNew<vtkRenderPassCollection> chain;
    chain->AddItem(baker);
    chain->AddItem(shadowPass);
    vtkNew<vtkSequencePass> chainSequence;
    chainSequence->SetPasses(chain);
    vtkNew<vtkCameraPass> chainCamera;
    chainCamera->SetDelegatePass(chainSequence);
    renderer->SetPass(chainCamera);
    window->Render();
    const bool hasShadows = baker->GetHasShadows();
    renderer->SetPass(nullptr);
    chainCamera->ReleaseGraphicsResources(window);
    return hasShadows;
  };

  const double lit = unshadowed();
  // Shadows and a deep framebuffer appear in the same frame: the scene bind group must wait for
  // the shadow maps it binds (the test fails on a validation error).
  renderer->UseShadowsOn();
  cube->GetProperty()->SetOpacity(0.5);
  window->Render();
  cube->GetProperty()->SetOpacity(1.0);
  window->Render();
  check("Shadows", lit);

  // The maps are drawn again with another resolution.
  wgpuRenderer->SetShadowMapResolution(256);
  check("Maps of 256 texels", lit);
  wgpuRenderer->SetShadowMapResolution(2048);
  check("Maps of 2048 texels", lit);
  wgpuRenderer->SetShadowMapResolution(1024);

  // A prop that the camera does not see still casts its shadow, with and without render bundles,
  // which undo the culling.
  camera->SetFocalPoint(-1.0, 0.0, 0.0);
  camera->SetPosition(-1.0, 0.0, 10.0);
  camera->SetParallelScale(0.4);
  check("Occluder out of view", lit, -1.35);
  wgpuRenderer->SetUseRenderBundles(false);
  check("Occluder out of view, without render bundles", lit, -1.35);
  cube->SetPosition(0.0, 3.0, 0.0);
  if (std::abs(shadowed() - lit) > 3.0)
  {
    std::cerr << "The shadow did not follow a cube that the camera does not see." << std::endl;
    success = false;
  }
  cube->SetPosition(0.0, 0.0, 0.0);
  check("Occluder back, without render bundles", lit, -1.35);
  camera->SetFocalPoint(0.0, 0.0, 0.0);
  camera->SetPosition(0.0, 0.0, 10.0);
  camera->SetParallelScale(2.0);
  check("Without render bundles", lit);
  wgpuRenderer->SetUseRenderBundles(true);
  check("With render bundles again", lit);

  // The window can change its size.
  window->SetSize(400, 240);
  check("Resized window", lit);
  window->SetSize(300, 300);

  // A second light, from the other side: each one lights the shadow of the other.
  vtkNew<vtkLight> secondLight;
  secondLight->SetPosition(-1.0, 0.0, 2.0);
  secondLight->SetFocalPoint(0.0, 0.0, 0.0);
  // Together, the two lights do not saturate the plane.
  secondLight->SetIntensity(0.5);
  light->SetIntensity(0.5);
  renderer->UseShadowsOff();
  renderer->AddLight(secondLight);
  const double litByBoth = shadowed();
  renderer->UseShadowsOn();
  const double litBySecond = shadowed();
  const double litByFirst = ::Probe(window, renderer, 0.9, 0.0, 0.0);
  if (std::abs(litBySecond - 0.5 * litByBoth) > 0.1 * litByBoth ||
    std::abs(litByFirst - 0.5 * litByBoth) > 0.1 * litByBoth ||
    std::abs(::Probe(window, renderer, 0.0, 1.5, 0.0) - litByBoth) > 3.0)
  {
    std::cerr << "Two lights: " << litBySecond << " and " << litByFirst << " in their shadows, for "
              << litByBoth << " without shadows." << std::endl;
    success = false;
  }
  // The keys of the lights tell which one casts shadows, and modify neither light.
  vtkNew<vtkInformation> castsShadows;
  castsShadows->Set(vtkLight::CAST_SHADOWS(), 1);
  vtkNew<vtkInformation> castsNoShadows;
  castsNoShadows->Set(vtkLight::CAST_SHADOWS(), 0);
  light->SetInformation(castsShadows);
  secondLight->SetInformation(castsNoShadows);
  if (std::abs(shadowed() - 0.5 * litByBoth) > 0.1 * litByBoth ||
    std::abs(::Probe(window, renderer, 0.9, 0.0, 0.0) - litByBoth) > 3.0)
  {
    std::cerr << "Only the first light should cast shadows." << std::endl;
    success = false;
  }
  castsShadows->Set(vtkLight::CAST_SHADOWS(), 0);
  castsNoShadows->Set(vtkLight::CAST_SHADOWS(), 1);
  if (std::abs(shadowed() - litByBoth) > 3.0 ||
    std::abs(::Probe(window, renderer, 0.9, 0.0, 0.0) - 0.5 * litByBoth) > 0.1 * litByBoth)
  {
    std::cerr << "Only the second light should cast shadows, once the keys are swapped."
              << std::endl;
    success = false;
  }
  light->SetInformation(nullptr);
  renderer->RemoveLight(secondLight);
  light->SetIntensity(1.0);
  check("One light again", lit);

  // A clipping plane of the mapper that moves changes what casts the shadow.
  vtkNew<vtkPlane> clippingPlane;
  clippingPlane->SetNormal(1.0, 0.0, 0.0);
  clippingPlane->SetOrigin(-10.0, 0.0, 0.0);
  cubeMapper->AddClippingPlane(clippingPlane);
  check("Clipping plane that keeps the cube", lit);
  clippingPlane->SetOrigin(1.0, 0.0, 0.0);
  if (std::abs(shadowed() - lit) > 3.0)
  {
    std::cerr << "A cube that is clipped away still casts its shadow." << std::endl;
    success = false;
  }
  cubeMapper->RemoveAllClippingPlanes();
  check("Without the clipping plane", lit);

  // The source of a glyph mapper that changes moves the shadow of the glyph.
  vtkNew<vtkPoints> glyphPoints;
  glyphPoints->InsertNextPoint(0.0, 0.0, 0.0);
  vtkNew<vtkPolyData> glyphInput;
  glyphInput->SetPoints(glyphPoints);
  vtkNew<vtkCubeSource> glyphSource;
  glyphSource->SetCenter(0.0, 0.0, 1.0);
  vtkNew<vtkGlyph3DMapper> glyphMapper;
  glyphMapper->SetInputData(glyphInput);
  glyphMapper->SetSourceConnection(glyphSource->GetOutputPort());
  vtkNew<vtkActor> glyph;
  glyph->SetMapper(glyphMapper);
  cube->VisibilityOff();
  renderer->AddActor(glyph);
  check("Glyph", lit);
  glyphSource->SetCenter(0.0, 1.3, 1.0);
  if (std::abs(shadowed() - lit) > 3.0)
  {
    std::cerr << "The shadow did not follow the source of a glyph mapper." << std::endl;
    success = false;
  }
  // So does a leaf of its table of sources that changes, which does not modify the table.
  glyphSource->SetCenter(0.0, 0.0, 1.0);
  glyphSource->Update();
  vtkNew<vtkPolyData> sourceLeaf;
  sourceLeaf->DeepCopy(glyphSource->GetOutput());
  vtkNew<vtkMultiBlockDataSet> sourceTable;
  sourceTable->SetBlock(0, sourceLeaf);
  glyphMapper->SetSourceTableTree(sourceTable);
  glyphMapper->UseSourceTableTreeOn();
  check("Glyph from a table of sources", lit);
  vtkPoints* leafPoints = sourceLeaf->GetPoints();
  for (vtkIdType i = 0; i < leafPoints->GetNumberOfPoints(); ++i)
  {
    double point[3];
    leafPoints->GetPoint(i, point);
    leafPoints->SetPoint(i, point[0], point[1] + 1.3, point[2]);
  }
  leafPoints->Modified();
  sourceLeaf->Modified();
  if (std::abs(shadowed() - lit) > 3.0)
  {
    std::cerr << "The shadow did not follow a leaf of the table of sources of a glyph mapper."
              << std::endl;
    success = false;
  }
  renderer->RemoveActor(glyph);
  cube->VisibilityOn();
  check("Without the glyph", lit);

  // A flat occluder across a directional light, over a plane that casts no shadow: the bounds of
  // the occluders have no depth along the light.
  {
    vtkNew<vtkPlaneSource> plateSource;
    vtkNew<vtkPolyDataMapper> plateMapper;
    plateMapper->SetInputConnection(plateSource->GetOutputPort());
    vtkNew<vtkActor> plate;
    plate->SetMapper(plateMapper);
    vtkNew<vtkInformation> groundKeys;
    groundKeys->Set(vtkProp::SHADOW_OCCLUDER(), 0);
    ground->SetPropertyKeys(groundKeys);
    cube->VisibilityOff();
    renderer->AddActor(plate);
    light->SetPosition(0.0, 0.0, 2.0);
    light->SetFocalPoint(0.0, 0.0, 0.0);
    // The camera looks at the plane from below the plate's edge.
    camera->SetPosition(0.0, -10.0, 1.0);
    camera->SetFocalPoint(0.0, 0.0, 0.0);
    camera->SetViewUp(0.0, 0.0, 1.0);
    camera->SetClippingRange(1.0, 30.0);
    // The nearest occluder must not fall on the near plane of the light, whatever its height.
    for (double height : { 0.6, 0.8, 1.0, 1.6 })
    {
      plateSource->SetOrigin(-0.5, -0.5, height);
      plateSource->SetPoint1(0.5, -0.5, height);
      plateSource->SetPoint2(-0.5, 0.5, height);
      const double under = ::Probe(window, renderer, 0.0, -0.3, 0.0);
      const double beside = ::Probe(window, renderer, 1.5, -0.3, 0.0);
      if (under > 0.25 * beside)
      {
        std::cerr << "A flat occluder across the light at z = " << height
                  << " casts no shadow: " << under << " under it, " << beside << " beside it."
                  << std::endl;
        success = false;
      }
    }
    renderer->RemoveActor(plate);
    cube->VisibilityOn();
    ground->SetPropertyKeys(nullptr);
    light->SetPosition(1.0, 0.0, 2.0);
    light->SetFocalPoint(0.0, 0.0, 0.0);
    camera->SetPosition(0.0, 0.0, 10.0);
    camera->SetFocalPoint(0.0, 0.0, 0.0);
    camera->SetViewUp(0.0, 1.0, 0.0);
    camera->SetClippingRange(1.0, 20.0);
    check("After the flat occluder", lit);
  }

  // A camera light with a user light transform: the shadow follows the light that the props are
  // lit with. In camera light coordinates, the camera is at (0, 0, 1) and its focal point at the
  // origin, 10 units away: this camera light is the scene light above.
  {
    renderer->RemoveLight(light);
    vtkNew<vtkLight> cameraLight;
    cameraLight->SetLightTypeToCameraLight();
    cameraLight->SetPosition(0.1, 0.0, 0.2);
    cameraLight->SetFocalPoint(0.0, 0.0, 0.0);
    renderer->AddLight(cameraLight);
    check("Camera light", lit);
    // Half a turn about the view direction: the light comes from -x.
    vtkNew<vtkTransform> userTransform;
    userTransform->RotateZ(180.0);
    renderer->SetUserLightTransform(userTransform);
    const double left = ::Probe(window, renderer, -0.9, 0.0, 0.0);
    const double right = ::Probe(window, renderer, 0.9, 0.0, 0.0);
    if (std::abs(left - lit) > 3.0 || right > 0.25 * lit)
    {
      std::cerr << "The shadow does not follow the user light transform: " << left
                << " at x = -0.9, " << right << " at x = 0.9." << std::endl;
      success = false;
    }
    // Removing the transform, or setting another one, modifies neither the light nor a
    // transform.
    renderer->SetUserLightTransform(nullptr);
    check("Camera light without the user light transform", lit);
    vtkNew<vtkTransform> otherTransform;
    otherTransform->RotateZ(180.0);
    renderer->SetUserLightTransform(userTransform);
    ::Probe(window, renderer, 0.0, 0.0, 0.0);
    renderer->SetUserLightTransform(nullptr);
    ::Probe(window, renderer, 0.0, 0.0, 0.0);
    renderer->SetUserLightTransform(otherTransform);
    if (std::abs(::Probe(window, renderer, -0.9, 0.0, 0.0) - lit) > 3.0 ||
      ::Probe(window, renderer, 0.9, 0.0, 0.0) > 0.25 * lit)
    {
      std::cerr << "The shadow does not follow another user light transform." << std::endl;
      success = false;
    }
    // vtkWebGPULight transforms the direction of a light as a normal: a scale along x makes the
    // light steeper, not flatter. The shadow then covers x from -0.75 to 0.42.
    vtkNew<vtkTransform> scale;
    scale->Scale(3.0, 1.0, 1.0);
    renderer->SetUserLightTransform(scale);
    renderer->UseShadowsOff();
    const double litScaled = ::Probe(window, renderer, -0.9, 0.0, 0.0);
    renderer->UseShadowsOn();
    if (std::abs(::Probe(window, renderer, -0.9, 0.0, 0.0) - litScaled) > 3.0 ||
      ::Probe(window, renderer, -0.65, 0.0, 0.0) > 0.25 * litScaled)
    {
      std::cerr << "The shadow of a scaled camera light is not where the light comes from: "
                << ::Probe(window, renderer, -0.9, 0.0, 0.0) << " at x = -0.9, "
                << ::Probe(window, renderer, -0.65, 0.0, 0.0) << " at x = -0.65." << std::endl;
      success = false;
    }
    renderer->SetUserLightTransform(nullptr);
    renderer->RemoveLight(cameraLight);

    // A headlight keeps the direction of the camera, whatever the user light transform: its
    // shadow stays under the cube, which hides it from above.
    vtkNew<vtkLight> headlight;
    headlight->SetLightTypeToHeadlight();
    vtkNew<vtkInformation> headlightKeys;
    headlightKeys->Set(vtkLight::CAST_SHADOWS(), 1);
    headlight->SetInformation(headlightKeys);
    renderer->AddLight(headlight);
    vtkNew<vtkTransform> tilt;
    tilt->RotateY(30.0);
    renderer->SetUserLightTransform(tilt);
    renderer->UseShadowsOff();
    const double headlit = ::Probe(window, renderer, -0.9, 0.0, 0.0);
    renderer->UseShadowsOn();
    for (double x : { -0.9, 0.9 })
    {
      if (std::abs(::Probe(window, renderer, x, 0.0, 0.0) - headlit) > 3.0)
      {
        std::cerr << "The shadow of a headlight moved with the user light transform: "
                  << ::Probe(window, renderer, x, 0.0, 0.0) << " at x = " << x << " for " << headlit
                  << " without shadows." << std::endl;
        success = false;
      }
    }
    renderer->SetUserLightTransform(nullptr);
    // Without LightFollowCamera, the position of a headlight stays where the camera was, yet it
    // still lights along the view direction of the camera.
    camera->SetPosition(5.0, 0.0, 10.0);
    ::Probe(window, renderer, 0.0, 0.0, 0.0);
    renderer->LightFollowCameraOff();
    camera->SetPosition(0.0, 0.0, 10.0);
    for (double x : { -0.9, 0.9 })
    {
      if (std::abs(::Probe(window, renderer, x, 0.0, 0.0) - headlit) > 3.0)
      {
        std::cerr << "The shadow of a headlight that does not follow the camera is not along the "
                     "view: "
                  << ::Probe(window, renderer, x, 0.0, 0.0) << " at x = " << x << " for " << headlit
                  << " without shadows." << std::endl;
        success = false;
      }
    }
    renderer->LightFollowCameraOn();
    // vtkWebGPULight ignores Positional for a headlight, and so do its shadows. Seen from the
    // camera, a point light would shadow the plane up to x = 0.59.
    headlight->PositionalOn();
    if (std::abs(::Probe(window, renderer, 0.55, 0.0, 0.0) - headlit) > 3.0)
    {
      std::cerr << "A positional headlight casts its shadow from the camera: "
                << ::Probe(window, renderer, 0.55, 0.0, 0.0) << " at x = 0.55 for " << headlit
                << " without shadows." << std::endl;
      success = false;
    }
    headlight->PositionalOff();

    // With physically based shading, a lone headlight lights a point along its ray to the camera,
    // which nothing hides from a point that a perspective camera sees.
    renderer->RemoveLight(light);
    ground->GetProperty()->SetInterpolationToPBR();
    // From z = 3, the ray from x = 0.81 on the plane to the camera passes beside the cube, which
    // covers that point along the view direction.
    camera->ParallelProjectionOff();
    camera->SetViewAngle(80.0);
    camera->SetPosition(0.0, 0.0, 3.0);
    camera->SetClippingRange(0.1, 10.0);
    cube->SetPosition(1.25, 0.0, 0.0);
    renderer->UseShadowsOff();
    const double pbrHeadlit = ::Probe(window, renderer, 0.81, 0.0, 0.0);
    renderer->UseShadowsOn();
    if (pbrHeadlit < 50.0 || std::abs(::Probe(window, renderer, 0.81, 0.0, 0.0) - pbrHeadlit) > 3.0)
    {
      std::cerr << "A lone headlight shadows a point that the camera sees with physically based "
                   "shading: "
                << ::Probe(window, renderer, 0.81, 0.0, 0.0) << " for " << pbrHeadlit
                << " without shadows." << std::endl;
      success = false;
    }
    // With a parallel projection too, the lone headlight lights from the position of the camera,
    // which its shadow map does not see from. (Along a parallel view, the map along the view
    // direction cannot shadow a visible point anyway: this only checks the image.)
    cube->SetPosition(0.0, 0.0, 0.0);
    camera->ParallelProjectionOn();
    renderer->UseShadowsOff();
    const double parallelHeadlit = ::Probe(window, renderer, 0.75, 0.0, 0.0);
    renderer->UseShadowsOn();
    if (std::abs(::Probe(window, renderer, 0.75, 0.0, 0.0) - parallelHeadlit) > 3.0)
    {
      std::cerr << "A lone headlight shadows a physically based plane with a parallel camera: "
                << ::Probe(window, renderer, 0.75, 0.0, 0.0) << " for " << parallelHeadlit
                << " without shadows." << std::endl;
      success = false;
    }
    camera->SetPosition(0.0, 0.0, 10.0);
    camera->SetClippingRange(1.0, 20.0);
    ground->GetProperty()->SetInterpolationToGouraud();

    // The model transform of the camera turns the view direction, and the headlight with it: the
    // frame must be the one of a camera moved to the same model view matrix.
    auto captureFrame = [&]()
    {
      window->Render();
      vtkNew<vtkUnsignedCharArray> pixels;
      window->GetRGBACharPixelData(0, 0, 299, 299, 0, pixels);
      return std::vector<unsigned char>(
        pixels->GetPointer(0), pixels->GetPointer(0) + pixels->GetNumberOfValues());
    };
    vtkNew<vtkTransform> modelTransform;
    modelTransform->RotateY(45.0);
    camera->SetModelTransformMatrix(modelTransform->GetMatrix());
    camera->SetClippingRange(1.0, 30.0);
    const std::vector<unsigned char> turned = captureFrame();
    vtkNew<vtkMatrix4x4> identity;
    camera->SetModelTransformMatrix(identity);
    camera->SetPosition(-std::sqrt(50.0), 0.0, std::sqrt(50.0));
    camera->SetFocalPoint(0.0, 0.0, 0.0);
    camera->SetViewUp(0.0, 1.0, 0.0);
    camera->SetClippingRange(1.0, 30.0);
    const std::vector<unsigned char> moved = captureFrame();
    // The two cameras have the same matrices up to rounding, which can move the edge of a shadow
    // or of a prop by a pixel here and there: a headlight that ignores the transform moves whole
    // shadows.
    int differentPixels = 0;
    for (std::size_t i = 0; i + 3 < turned.size(); i += 4)
    {
      int difference = 0;
      for (std::size_t channel = 0; channel < 3; ++channel)
      {
        difference =
          std::max(difference, std::abs(int(turned[i + channel]) - int(moved[i + channel])));
      }
      differentPixels += difference > 3 ? 1 : 0;
    }
    if (differentPixels > 30)
    {
      std::cerr << "The shadow of a headlight ignores the model transform of the camera: "
                << differentPixels
                << " pixels of the frame differ from the one of the moved camera." << std::endl;
      success = false;
    }
    camera->SetPosition(0.0, 0.0, 10.0);
    camera->SetFocalPoint(0.0, 0.0, 0.0);
    camera->SetViewUp(0.0, 1.0, 0.0);
    camera->SetClippingRange(1.0, 20.0);
    renderer->RemoveLight(headlight);
    renderer->AddLight(light);
    check("Scene light again", lit);
  }

  // A small occluder close to a spot light: the near plane of the light must not clip it. Its
  // shadow covers the plane around x = 1.
  {
    vtkNew<vtkCubeSource> chipSource;
    chipSource->SetCenter(0.006, 0.0, 5.96);
    chipSource->SetXLength(0.01);
    chipSource->SetYLength(0.01);
    chipSource->SetZLength(0.01);
    vtkNew<vtkPolyDataMapper> chipMapper;
    chipMapper->SetInputConnection(chipSource->GetOutputPort());
    vtkNew<vtkActor> chip;
    chip->SetMapper(chipMapper);
    cube->VisibilityOff();
    renderer->AddActor(chip);
    light->SetPositional(true);
    light->SetPosition(0.0, 0.0, 6.0);
    light->SetFocalPoint(0.0, 0.0, 0.0);
    light->SetConeAngle(30.0);
    camera->SetClippingRange(1.0, 20.0);
    renderer->UseShadowsOff();
    const double chipLit = ::Probe(window, renderer, 0.9, 0.0, 0.0);
    renderer->UseShadowsOn();
    if (::Probe(window, renderer, 0.9, 0.0, 0.0) > 0.25 * chipLit)
    {
      std::cerr << "A small occluder next to a spot light casts no shadow: "
                << ::Probe(window, renderer, 0.9, 0.0, 0.0) << " for " << chipLit
                << " without shadows." << std::endl;
      success = false;
    }
    renderer->RemoveActor(chip);
    cube->VisibilityOn();
    light->SetPositional(false);
    light->SetPosition(1.0, 0.0, 2.0);
    light->SetFocalPoint(0.0, 0.0, 0.0);
    check("After the small occluder", lit);
  }

  // A translucent prop lets 1 - opacity of the light through, tinted by its color in proportion to
  // its opacity, to what is behind it, with and without the deep framebuffer. The light crosses
  // two faces of the red cube: of opacity 0.5, each lets 0.5 * (1, 0.5, 0.5) of it through to the
  // plane, and of opacity 0.2, 0.8 * (1, 0.8, 0.8).
  {
    cube->GetProperty()->SetColor(1.0, 0.0, 0.0);
    auto checkColor = [&](const std::string& name, const std::array<double, 3>& color,
                        const std::array<double, 3>& expected)
    {
      for (int i = 0; i < 3; ++i)
      {
        if (std::abs(color[i] - expected[i] * lit) > 8.0)
        {
          std::cerr << name << ": (" << color[0] << ", " << color[1] << ", " << color[2]
                    << ") instead of (" << expected[0] * lit << ", " << expected[1] * lit << ", "
                    << expected[2] * lit << ")." << std::endl;
          success = false;
          return;
        }
      }
    };
    for (const bool deepFramebuffer : { true, false })
    {
      wgpuRenderer->SetUseDeepFramebufferTransparency(deepFramebuffer);
      const std::string mode =
        deepFramebuffer ? " with the deep framebuffer" : " without the deep framebuffer";
      cube->GetProperty()->SetOpacity(0.5);
      window->Render();
      checkColor("Shadow of a red cube of opacity 0.5" + mode,
        ::ProbeColor(window, renderer, -0.9, 0.0, 0.0), { 0.25, 0.0625, 0.0625 });
      checkColor("Outside of the shadow of a translucent cube" + mode,
        ::ProbeColor(window, renderer, 1.5, 0.0, 0.0), { 1.0, 1.0, 1.0 });
      cube->GetProperty()->SetOpacity(0.2);
      window->Render();
      checkColor("Shadow of a red cube of opacity 0.2" + mode,
        ::ProbeColor(window, renderer, -0.9, 0.0, 0.0), { 0.64, 0.4096, 0.4096 });
    }
    wgpuRenderer->SetUseDeepFramebufferTransparency(true);
    cube->GetProperty()->SetOpacity(0.5);

    // An opaque box between the light and the translucent cube is in front of it: the light that
    // reaches its top is not tinted. The box casts no shadow, so the translucent cube is drawn
    // into the maps behind it too, as it is behind a translucent prop.
    vtkNew<vtkCubeSource> boxSource;
    boxSource->SetCenter(0.4, 0.0, 2.3);
    boxSource->SetXLength(0.3);
    boxSource->SetYLength(0.3);
    boxSource->SetZLength(0.3);
    vtkNew<vtkPolyDataMapper> boxMapper;
    boxMapper->SetInputConnection(boxSource->GetOutputPort());
    vtkNew<vtkActor> box;
    box->SetMapper(boxMapper);
    vtkNew<vtkInformation> receiverOnly;
    receiverOnly->Set(vtkProp::SHADOW_OCCLUDER(), 0);
    box->SetPropertyKeys(receiverOnly);
    renderer->AddActor(box);
    window->Render();
    checkColor("Top of an opaque box in front of a translucent cube",
      ::ProbeColor(window, renderer, 0.4, 0.0, 2.45), { 1.0, 1.0, 1.0 });
    renderer->RemoveActor(box);

    // A key of 0 keeps the translucent cube from casting its shadow.
    vtkNew<vtkInformation> noTranslucentShadow;
    noTranslucentShadow->Set(vtkProp::SHADOW_OCCLUDER(), 0);
    cube->SetPropertyKeys(noTranslucentShadow);
    window->Render();
    checkColor("A translucent cube with a key of 0", ::ProbeColor(window, renderer, -0.9, 0.0, 0.0),
      { 1.0, 1.0, 1.0 });
    cube->SetPropertyKeys(nullptr);
    cube->GetProperty()->SetOpacity(1.0);
    cube->GetProperty()->SetColor(1.0, 1.0, 1.0);
    check("After the translucent cube", lit);

    // A composite prop with an opaque block, where the cube is, and a translucent one at y = 1.5:
    // the first one casts its whole shadow, and each of the two faces of the second one that the
    // light crosses lets half of it through.
    cube->VisibilityOff();
    vtkNew<vtkCubeSource> opaqueBlock;
    opaqueBlock->SetCenter(0.0, 0.0, 1.0);
    opaqueBlock->Update();
    vtkNew<vtkCubeSource> translucentBlock;
    translucentBlock->SetCenter(0.0, 1.5, 1.0);
    translucentBlock->Update();
    vtkNew<vtkMultiBlockDataSet> mixedBlocks;
    mixedBlocks->SetBlock(0, opaqueBlock->GetOutput());
    mixedBlocks->SetBlock(1, translucentBlock->GetOutput());
    vtkNew<vtkCompositeDataDisplayAttributes> mixedAttributes;
    mixedAttributes->SetBlockOpacity(translucentBlock->GetOutput(), 0.5);
    vtkNew<vtkCompositePolyDataMapper> mixedMapper;
    mixedMapper->SetInputDataObject(mixedBlocks);
    mixedMapper->SetCompositeDataDisplayAttributes(mixedAttributes);
    vtkNew<vtkActor> mixed;
    mixed->SetMapper(mixedMapper);
    renderer->AddActor(mixed);
    for (const bool deepFramebuffer : { true, false })
    {
      wgpuRenderer->SetUseDeepFramebufferTransparency(deepFramebuffer);
      const std::string mode =
        deepFramebuffer ? " with the deep framebuffer" : " without the deep framebuffer";
      check("Opaque block of a composite prop with a translucent block" + mode, lit);
      checkColor("Translucent block of a composite prop" + mode,
        ::ProbeColor(window, renderer, -0.9, 1.5, 0.0), { 0.25, 0.25, 0.25 });
      // A shadow that removes half of the light shows that the opaque block is drawn into the
      // opaque maps alone: drawn into the maps of the translucent props too, it would remove half
      // of what is left.
      light->SetShadowAttenuation(0.5);
      window->Render();
      checkColor("Opaque block of a composite prop, with an attenuation of 0.5" + mode,
        ::ProbeColor(window, renderer, -0.9, 0.0, 0.0), { 0.5, 0.5, 0.5 });
      checkColor("Translucent block of a composite prop, with an attenuation of 0.5" + mode,
        ::ProbeColor(window, renderer, -0.9, 1.5, 0.0), { 0.625, 0.625, 0.625 });
      light->SetShadowAttenuation(1.0);
    }
    wgpuRenderer->SetUseDeepFramebufferTransparency(true);
    // An actor forced to be opaque draws all of its blocks with the opaque geometry, which cast
    // whole shadows.
    mixed->ForceOpaqueOn();
    window->Render();
    checkColor("Translucent block of a composite prop forced to be opaque",
      ::ProbeColor(window, renderer, -0.9, 1.5, 0.0), { 0.0, 0.0, 0.0 });
    // Forced to be both, it is opaque, as vtkWebGPUActor tells.
    mixed->ForceTranslucentOn();
    window->Render();
    checkColor("Opaque block of a composite prop forced to be opaque and translucent",
      ::ProbeColor(window, renderer, -0.9, 0.0, 0.0), { 0.0, 0.0, 0.0 });
    checkColor("Translucent block of a composite prop forced to be opaque and translucent",
      ::ProbeColor(window, renderer, -0.9, 1.5, 0.0), { 0.0, 0.0, 0.0 });
    mixed->ForceTranslucentOff();
    mixed->ForceOpaqueOff();
    renderer->RemoveActor(mixed);

    // A block whose scalars are translucent is a translucent block, whatever its opacity: red, of
    // alpha 128, it tints the shadow as the red cube of opacity 0.5 does. Opaque at first, it casts
    // a whole shadow; its scalars are then made translucent in place, and the composite dataset is
    // modified, which tells the mapper to look at its blocks again.
    vtkNew<vtkPolyData> scalarBlock;
    scalarBlock->ShallowCopy(opaqueBlock->GetOutput());
    vtkNew<vtkUnsignedCharArray> scalarColors;
    scalarColors->SetNumberOfComponents(4);
    scalarColors->SetNumberOfTuples(scalarBlock->GetNumberOfPoints());
    for (vtkIdType point = 0; point < scalarBlock->GetNumberOfPoints(); ++point)
    {
      const unsigned char red[4] = { 255, 0, 0, 255 };
      scalarColors->SetTypedTuple(point, red);
    }
    scalarBlock->GetPointData()->SetScalars(scalarColors);
    vtkNew<vtkMultiBlockDataSet> scalarBlocks;
    scalarBlocks->SetBlock(0, scalarBlock);
    vtkNew<vtkCompositePolyDataMapper> scalarMapper;
    scalarMapper->SetInputDataObject(scalarBlocks);
    scalarMapper->SetColorModeToDirectScalars();
    vtkNew<vtkActor> scalarActor;
    scalarActor->SetMapper(scalarMapper);
    renderer->AddActor(scalarActor);
    window->Render();
    checkColor("Shadow of a block with opaque red scalars",
      ::ProbeColor(window, renderer, -0.9, 0.0, 0.0), { 0.0, 0.0, 0.0 });
    for (vtkIdType point = 0; point < scalarBlock->GetNumberOfPoints(); ++point)
    {
      scalarColors->SetComponent(point, 3, 128);
    }
    scalarColors->Modified();
    scalarBlocks->Modified();
    for (const bool deepFramebuffer : { true, false })
    {
      wgpuRenderer->SetUseDeepFramebufferTransparency(deepFramebuffer);
      const std::string mode =
        deepFramebuffer ? " with the deep framebuffer" : " without the deep framebuffer";
      window->Render();
      checkColor("Shadow of a block with translucent red scalars" + mode,
        ::ProbeColor(window, renderer, -0.9, 0.0, 0.0), { 0.25, 0.0625, 0.0625 });
    }
    wgpuRenderer->SetUseDeepFramebufferTransparency(true);
    renderer->RemoveActor(scalarActor);

    // The blocks of a composite prop are opaque or translucent with the texture of the actor too,
    // whose image changes in place: translucent, its block lets the light through, and opaque
    // again, it casts its whole shadow.
    vtkNew<vtkImageData> blockTextureImage;
    blockTextureImage->SetDimensions(2, 2, 1);
    blockTextureImage->AllocateScalars(VTK_UNSIGNED_CHAR, 4);
    auto* blockTexels = static_cast<unsigned char*>(blockTextureImage->GetScalarPointer());
    auto setBlockTextureAlpha = [&](unsigned char alpha)
    {
      for (int texel = 0; texel < 4; ++texel)
      {
        const unsigned char white[4] = { 255, 255, 255, alpha };
        std::copy_n(white, 4, blockTexels + 4 * texel);
      }
      blockTextureImage->GetPointData()->GetScalars()->Modified();
    };
    setBlockTextureAlpha(128);
    vtkNew<vtkTexture> blockTexture;
    blockTexture->SetInputData(blockTextureImage);
    blockTexture->InterpolateOff();
    // The cube source gives its points texture coordinates.
    vtkNew<vtkMultiBlockDataSet> texturedBlocks;
    texturedBlocks->SetBlock(0, opaqueBlock->GetOutput());
    vtkNew<vtkCompositePolyDataMapper> texturedMapper;
    texturedMapper->SetInputDataObject(texturedBlocks);
    vtkNew<vtkActor> texturedActor;
    texturedActor->SetMapper(texturedMapper);
    texturedActor->SetTexture(blockTexture);
    renderer->AddActor(texturedActor);
    for (const bool deepFramebuffer : { true, false })
    {
      wgpuRenderer->SetUseDeepFramebufferTransparency(deepFramebuffer);
      const std::string mode =
        deepFramebuffer ? " with the deep framebuffer" : " without the deep framebuffer";
      setBlockTextureAlpha(128);
      window->Render();
      checkColor("Shadow of a block with a translucent texture" + mode,
        ::ProbeColor(window, renderer, -0.9, 0.0, 0.0), { 0.25, 0.25, 0.25 });
      setBlockTextureAlpha(255);
      window->Render();
      checkColor("Shadow of a block whose texture became opaque" + mode,
        ::ProbeColor(window, renderer, -0.9, 0.0, 0.0), { 0.0, 0.0, 0.0 });
    }
    setBlockTextureAlpha(128);
    wgpuRenderer->SetUseDeepFramebufferTransparency(true);
    window->Render();
    checkColor("Shadow of a block whose texture became translucent again",
      ::ProbeColor(window, renderer, -0.9, 0.0, 0.0), { 0.25, 0.25, 0.25 });
    // So does the image that a filter makes for the texture, in the first frame: nothing else
    // updates the filter before the props are sorted into the maps.
    vtkNew<vtkPassThrough> textureFilter;
    textureFilter->DeepCopyInputOn();
    textureFilter->SetInputData(blockTextureImage);
    blockTexture->SetInputConnection(textureFilter->GetOutputPort());
    for (const bool deepFramebuffer : { true, false })
    {
      wgpuRenderer->SetUseDeepFramebufferTransparency(deepFramebuffer);
      const std::string mode =
        deepFramebuffer ? " with the deep framebuffer" : " without the deep framebuffer";
      setBlockTextureAlpha(255);
      window->Render();
      checkColor("Shadow of a block whose texture a filter made opaque" + mode,
        ::ProbeColor(window, renderer, -0.9, 0.0, 0.0), { 0.0, 0.0, 0.0 });
      setBlockTextureAlpha(128);
      window->Render();
      checkColor("Shadow of a block whose texture a filter made translucent" + mode,
        ::ProbeColor(window, renderer, -0.9, 0.0, 0.0), { 0.25, 0.25, 0.25 });
    }
    wgpuRenderer->SetUseDeepFramebufferTransparency(true);
    renderer->RemoveActor(texturedActor);
    // The filter of a texture is left alone while its actor is a part of a hidden assembly.
    vtkNew<vtkAssembly> hiddenGroup;
    hiddenGroup->AddPart(texturedActor);
    hiddenGroup->VisibilityOff();
    renderer->AddActor(hiddenGroup);
    setBlockTextureAlpha(255);
    const vtkMTimeType filtered = textureFilter->GetOutputDataObject(0)->GetMTime();
    window->Render();
    if (textureFilter->GetOutputDataObject(0)->GetMTime() != filtered)
    {
      std::cerr << "The filter of the texture of a part of a hidden assembly was updated."
                << std::endl;
      success = false;
    }
    renderer->RemoveActor(hiddenGroup);
    // And while it is a hidden part of an assembly whose other part casts shadows.
    vtkNew<vtkActor> castingSibling;
    castingSibling->SetMapper(cubeMapper);
    hiddenGroup->AddPart(castingSibling);
    hiddenGroup->VisibilityOn();
    texturedActor->VisibilityOff();
    renderer->AddActor(hiddenGroup);
    window->Render();
    setBlockTextureAlpha(128);
    const vtkMTimeType hiddenPart = textureFilter->GetOutputDataObject(0)->GetMTime();
    window->Render();
    if (textureFilter->GetOutputDataObject(0)->GetMTime() != hiddenPart)
    {
      std::cerr << "The filter of the texture of a hidden part of an assembly was updated."
                << std::endl;
      success = false;
    }
    renderer->RemoveActor(hiddenGroup);
    hiddenGroup->RemovePart(castingSibling);
    texturedActor->VisibilityOn();
    // So is the filter of the texture of an actor without a mapper, which draws nothing. The
    // first frame of the actor asks the texture, which was released with the composite prop,
    // whether it is translucent, which updates the filter once.
    vtkNew<vtkActor> texturedWithoutMapper;
    texturedWithoutMapper->SetTexture(blockTexture);
    renderer->AddActor(texturedWithoutMapper);
    window->Render();
    setBlockTextureAlpha(128);
    const vtkMTimeType unmapped = textureFilter->GetOutputDataObject(0)->GetMTime();
    window->Render();
    if (textureFilter->GetOutputDataObject(0)->GetMTime() != unmapped)
    {
      std::cerr << "The filter of the texture of an actor without a mapper was updated."
                << std::endl;
      success = false;
    }
    renderer->RemoveActor(texturedWithoutMapper);

    // The back faces of a block keep the opacity of the back face property of the actor, whatever
    // the opacity of the block: a plane that turns its back to the light, in a block of opacity 1
    // of an actor of opacity 0, casts the shadow of its back face property, red and of opacity
    // 0.5, or none when the property has an opacity of 0. Forced to be opaque, the actor casts a
    // whole shadow. The plane, at z = 1, shadows the ground from x = -1 to x = 0.
    vtkNew<vtkPlaneSource> backFacing;
    backFacing->SetOrigin(-0.5, -0.5, 1.0);
    backFacing->SetPoint1(-0.5, 0.5, 1.0);
    backFacing->SetPoint2(0.5, -0.5, 1.0);
    backFacing->Update();
    vtkNew<vtkMultiBlockDataSet> backFacingBlocks;
    backFacingBlocks->SetBlock(0, backFacing->GetOutput());
    vtkNew<vtkCompositeDataDisplayAttributes> backFacingAttributes;
    backFacingAttributes->SetBlockOpacity(backFacing->GetOutput(), 1.0);
    vtkNew<vtkCompositePolyDataMapper> backFacingMapper;
    backFacingMapper->SetInputDataObject(backFacingBlocks);
    backFacingMapper->SetCompositeDataDisplayAttributes(backFacingAttributes);
    vtkNew<vtkActor> backFacingActor;
    backFacingActor->SetMapper(backFacingMapper);
    backFacingActor->GetProperty()->SetOpacity(0.0);
    // The composite mapper gives both faces the color of the block, which is the actor's.
    backFacingActor->GetProperty()->SetColor(1.0, 0.0, 0.0);
    vtkNew<vtkProperty> backFaces;
    backFaces->SetColor(1.0, 0.0, 0.0);
    backFacingActor->SetBackfaceProperty(backFaces);
    renderer->AddActor(backFacingActor);
    for (const bool deepFramebuffer : { true, false })
    {
      wgpuRenderer->SetUseDeepFramebufferTransparency(deepFramebuffer);
      const std::string mode =
        deepFramebuffer ? " with the deep framebuffer" : " without the deep framebuffer";
      backFaces->SetOpacity(0.5);
      window->Render();
      checkColor("Shadow of the translucent back faces of an opaque block" + mode,
        ::ProbeColor(window, renderer, -0.75, 0.0, 0.0), { 0.5, 0.25, 0.25 });
      backFaces->SetOpacity(0.0);
      window->Render();
      checkColor("Shadow of the transparent back faces of an opaque block" + mode,
        ::ProbeColor(window, renderer, -0.75, 0.0, 0.0), { 1.0, 1.0, 1.0 });
    }
    wgpuRenderer->SetUseDeepFramebufferTransparency(true);
    backFacingActor->ForceOpaqueOn();
    window->Render();
    checkColor("Shadow of such a block forced to be opaque",
      ::ProbeColor(window, renderer, -0.75, 0.0, 0.0), { 0.0, 0.0, 0.0 });
    renderer->RemoveActor(backFacingActor);
    cube->VisibilityOn();
    check("Without the composite prop", lit);

    // The maps of the translucent props are drawn again when the image of the texture of a
    // translucent cube changes in place, which modifies neither the texture nor the actor.
    // An image of one texel would be a 1D texture.
    auto fill = [](vtkImageData* image, std::array<unsigned char, 4> color)
    {
      auto* texels = static_cast<unsigned char*>(image->GetScalarPointer());
      const int components = image->GetNumberOfScalarComponents();
      for (vtkIdType texel = 0; texel < image->GetNumberOfPoints(); ++texel)
      {
        std::copy_n(color.begin(), components, texels + texel * components);
      }
      image->Modified();
    };
    vtkNew<vtkImageData> textureImage;
    textureImage->SetDimensions(2, 2, 1);
    textureImage->AllocateScalars(VTK_UNSIGNED_CHAR, 3);
    fill(textureImage, { 255, 0, 0, 255 });
    vtkNew<vtkTexture> texture;
    texture->SetInputData(textureImage);
    texture->InterpolateOff();
    cube->SetTexture(texture);
    cube->GetProperty()->SetOpacity(0.5);
    window->Render();
    checkColor("Shadow of a translucent cube with a red texture",
      ::ProbeColor(window, renderer, -0.9, 0.0, 0.0), { 0.25, 0.0625, 0.0625 });
    fill(textureImage, { 0, 0, 255, 255 });
    window->Render();
    checkColor("Shadow of a translucent cube whose texture turned blue",
      ::ProbeColor(window, renderer, -0.9, 0.0, 0.0), { 0.0625, 0.0625, 0.25 });
    // So are they when the lookup table of a texture that maps its scalars changes.
    vtkNew<vtkImageData> scalarImage;
    scalarImage->SetDimensions(2, 2, 1);
    scalarImage->AllocateScalars(VTK_UNSIGNED_CHAR, 1);
    fill(scalarImage, { 0, 0, 0, 0 });
    vtkNew<vtkLookupTable> textureColors;
    textureColors->SetNumberOfTableValues(1);
    textureColors->SetTableRange(0.0, 1.0);
    textureColors->Build();
    textureColors->SetTableValue(0, 1.0, 0.0, 0.0, 1.0);
    vtkNew<vtkTexture> mappedTexture;
    mappedTexture->SetInputData(scalarImage);
    mappedTexture->SetColorModeToMapScalars();
    mappedTexture->SetLookupTable(textureColors);
    mappedTexture->InterpolateOff();
    cube->SetTexture(mappedTexture);
    window->Render();
    checkColor("Shadow of a translucent cube with a texture that maps its scalars to red",
      ::ProbeColor(window, renderer, -0.9, 0.0, 0.0), { 0.25, 0.0625, 0.0625 });
    textureColors->SetTableValue(0, 0.0, 0.0, 1.0, 1.0);
    window->Render();
    checkColor("Shadow of a translucent cube whose texture maps its scalars to blue",
      ::ProbeColor(window, renderer, -0.9, 0.0, 0.0), { 0.0625, 0.0625, 0.25 });
    cube->SetTexture(nullptr);

    // A physically based cube tints its shadow with its base color texture, whose alpha gives its
    // opacity, as in the frame.
    vtkNew<vtkImageData> baseColorImage;
    baseColorImage->SetDimensions(2, 2, 1);
    baseColorImage->AllocateScalars(VTK_UNSIGNED_CHAR, 4);
    fill(baseColorImage, { 0, 0, 255, 255 });
    vtkNew<vtkTexture> baseColor;
    baseColor->SetInputData(baseColorImage);
    baseColor->InterpolateOff();
    baseColor->UseSRGBColorSpaceOn();
    cube->GetProperty()->SetInterpolationToPBR();
    cube->GetProperty()->SetBaseColorTexture(baseColor);
    window->Render();
    checkColor("Shadow of a physically based cube with a blue base color texture",
      ::ProbeColor(window, renderer, -0.9, 0.0, 0.0), { 0.0625, 0.0625, 0.25 });
    fill(baseColorImage, { 0, 0, 255, 0 });
    window->Render();
    checkColor("Shadow of a physically based cube whose base color texture is transparent",
      ::ProbeColor(window, renderer, -0.9, 0.0, 0.0), { 1.0, 1.0, 1.0 });
    cube->GetProperty()->RemoveTexture("albedoTex");
    cube->GetProperty()->SetInterpolationToGouraud();
    cube->GetProperty()->SetOpacity(1.0);
    check("After the textured cubes", lit);

    // Hiding the last translucent prop fits the maps to the opaque props again: far away, it
    // stretched the maps of 256 texels so much that the cube cast no shadow.
    wgpuRenderer->SetShadowMapResolution(256);
    vtkNew<vtkCubeSource> farSource;
    farSource->SetCenter(1200.0, 0.0, 1.0);
    vtkNew<vtkPolyDataMapper> farMapper;
    farMapper->SetInputConnection(farSource->GetOutputPort());
    vtkNew<vtkActor> farCube;
    farCube->SetMapper(farMapper);
    farCube->GetProperty()->SetOpacity(0.5);
    renderer->AddActor(farCube);
    window->Render();
    farCube->VisibilityOff();
    check("After hiding a far translucent cube", lit);
    check("After hiding a far translucent cube, in the next frame", lit);
    // Of opacity 0, it lets all of the light through, and does not stretch the maps either.
    farCube->GetProperty()->SetOpacity(0.0);
    farCube->VisibilityOn();
    for (const bool deepFramebuffer : { true, false })
    {
      wgpuRenderer->SetUseDeepFramebufferTransparency(deepFramebuffer);
      check(std::string("With a far cube of opacity 0") +
          (deepFramebuffer ? " with the deep framebuffer" : " without the deep framebuffer"),
        lit);
    }
    wgpuRenderer->SetUseDeepFramebufferTransparency(true);
    renderer->RemoveActor(farCube);
    // Neither do the glyphs and the composite prop of opacity 0 whose blocks have no opacity of
    // their own.
    vtkNew<vtkPolyData> farPoint;
    vtkNew<vtkPoints> farPoints;
    farPoints->InsertNextPoint(1200.0, 0.0, 1.0);
    farPoint->SetPoints(farPoints);
    vtkNew<vtkCubeSource> farGlyphSource;
    vtkNew<vtkGlyph3DMapper> farGlyphMapper;
    farGlyphMapper->SetInputData(farPoint);
    farGlyphMapper->SetSourceConnection(farGlyphSource->GetOutputPort());
    vtkNew<vtkActor> farGlyph;
    farGlyph->SetMapper(farGlyphMapper);
    farGlyph->GetProperty()->SetOpacity(0.0);
    farSource->Update();
    vtkNew<vtkMultiBlockDataSet> farBlocks;
    farBlocks->SetBlock(0, farSource->GetOutput());
    vtkNew<vtkCompositeDataDisplayAttributes> farAttributes;
    vtkNew<vtkCompositePolyDataMapper> farBlocksMapper;
    farBlocksMapper->SetInputDataObject(farBlocks);
    farBlocksMapper->SetCompositeDataDisplayAttributes(farAttributes);
    vtkNew<vtkActor> farComposite;
    farComposite->SetMapper(farBlocksMapper);
    farComposite->GetProperty()->SetOpacity(0.0);
    for (vtkActor* farActor : { farGlyph.Get(), farComposite.Get() })
    {
      renderer->AddActor(farActor);
      for (const bool deepFramebuffer : { true, false })
      {
        wgpuRenderer->SetUseDeepFramebufferTransparency(deepFramebuffer);
        check(std::string("With ") +
            (farActor == farGlyph ? "a far glyph" : "a far composite prop") + " of opacity 0" +
            (deepFramebuffer ? " with the deep framebuffer" : " without the deep framebuffer"),
          lit);
      }
      renderer->RemoveActor(farActor);
    }
    wgpuRenderer->SetUseDeepFramebufferTransparency(true);
    wgpuRenderer->SetShadowMapResolution(1024);
    // An opacity of a block gives its fragments one that the opacity of the actor does not change:
    // the block of opacity 1 of a composite prop of opacity 0 casts its whole shadow.
    cube->VisibilityOff();
    vtkNew<vtkMultiBlockDataSet> nearBlocks;
    nearBlocks->SetBlock(0, cubeSource->GetOutput());
    vtkNew<vtkCompositeDataDisplayAttributes> nearAttributes;
    nearAttributes->SetBlockOpacity(cubeSource->GetOutput(), 1.0);
    vtkNew<vtkCompositePolyDataMapper> nearBlocksMapper;
    nearBlocksMapper->SetInputDataObject(nearBlocks);
    nearBlocksMapper->SetCompositeDataDisplayAttributes(nearAttributes);
    vtkNew<vtkActor> nearComposite;
    nearComposite->SetMapper(nearBlocksMapper);
    nearComposite->GetProperty()->SetOpacity(0.0);
    renderer->AddActor(nearComposite);
    for (const bool deepFramebuffer : { true, false })
    {
      wgpuRenderer->SetUseDeepFramebufferTransparency(deepFramebuffer);
      check(std::string("Block of opacity 1 of a composite prop of opacity 0") +
          (deepFramebuffer ? " with the deep framebuffer" : " without the deep framebuffer"),
        lit);
    }
    // Without one, the block has the opacity of the actor, once: of opacity 0.5, each of the two
    // faces that the light crosses lets half of it through, as those of the cube do.
    nearAttributes->RemoveBlockOpacities();
    nearComposite->GetProperty()->SetOpacity(0.5);
    for (const bool deepFramebuffer : { true, false })
    {
      wgpuRenderer->SetUseDeepFramebufferTransparency(deepFramebuffer);
      window->Render();
      checkColor(std::string("Shadow of a composite prop of opacity 0.5") +
          (deepFramebuffer ? " with the deep framebuffer" : " without the deep framebuffer"),
        ::ProbeColor(window, renderer, -0.9, 0.0, 0.0), { 0.25, 0.25, 0.25 });
    }
    wgpuRenderer->SetUseDeepFramebufferTransparency(true);
    renderer->RemoveActor(nearComposite);
    // The glyph mapper draws the glyphs of a block with a helper mapper and an actor that has
    // the opacity of the block, while its own actor chooses the passes: of opacity 0.5 or 0 with
    // a block of opacity 1, it is drawn with the translucent geometry, and the helper needs the
    // pipelines that draw the light that it lets through. The red glyph casts a shadow when the
    // frame draws it, over the top of the cube that it stands for, and none when it does not.
    vtkNew<vtkPolyData> blockPoint;
    vtkNew<vtkPoints> blockPoints;
    blockPoints->InsertNextPoint(0.0, 0.0, 0.0);
    blockPoint->SetPoints(blockPoints);
    vtkNew<vtkMultiBlockDataSet> glyphBlocks;
    glyphBlocks->SetBlock(0, blockPoint);
    vtkNew<vtkCompositeDataDisplayAttributes> glyphAttributes;
    glyphAttributes->SetBlockOpacity(blockPoint, 1.0);
    vtkNew<vtkGlyph3DMapper> blockGlyphMapper;
    blockGlyphMapper->SetInputDataObject(glyphBlocks);
    blockGlyphMapper->SetSourceConnection(cubeSource->GetOutputPort());
    blockGlyphMapper->SetBlockAttributes(glyphAttributes);
    vtkNew<vtkActor> blockGlyph;
    blockGlyph->SetMapper(blockGlyphMapper);
    blockGlyph->GetProperty()->SetColor(1.0, 0.0, 0.0);
    renderer->AddActor(blockGlyph);
    for (const double opacity : { 1.0, 0.5, 0.0 })
    {
      blockGlyph->GetProperty()->SetOpacity(opacity);
      for (const bool deepFramebuffer : { true, false })
      {
        wgpuRenderer->SetUseDeepFramebufferTransparency(deepFramebuffer);
        window->Render();
        const bool drawn = ::ProbeColor(window, renderer, 0.0, 0.0, 1.5)[1] < 0.9 * lit;
        const double green = ::ProbeColor(window, renderer, -0.9, 0.0, 0.0)[1];
        if (drawn ? green > 0.5 * lit : std::abs(green - lit) > 3.0)
        {
          std::cerr << "Glyph of a block of opacity 1 whose actor has an opacity of " << opacity
                    << (deepFramebuffer ? " with" : " without")
                    << " the deep framebuffer: " << (drawn ? "drawn" : "not drawn") << ", with "
                    << green << " of green in its shadow for " << lit << " without shadows."
                    << std::endl;
          success = false;
        }
        if (opacity > 0.0 && !drawn)
        {
          std::cerr << "The glyph of opacity " << opacity << " is not drawn." << std::endl;
          success = false;
        }
      }
    }
    wgpuRenderer->SetUseDeepFramebufferTransparency(true);
    renderer->RemoveActor(blockGlyph);
    cube->VisibilityOn();
  }

  // A visible cube that is also a part of a hidden assembly keeps its keys: the assembly is not
  // asked about its geometry, which would give its parts its own keys.
  {
    vtkNew<vtkAssembly> hidden;
    hidden->AddPart(cube);
    hidden->VisibilityOff();
    renderer->AddActor(hidden);
    vtkNew<vtkInformation> cubeKeys;
    cubeKeys->Set(vtkProp::SHADOW_OCCLUDER(), 0);
    cube->SetPropertyKeys(cubeKeys);
    for (int frame = 0; frame < 2; ++frame)
    {
      if (std::abs(shadowed() - lit) > 3.0)
      {
        std::cerr << "A cube that casts no shadows, in a hidden assembly, shadows the plane in "
                     "frame "
                  << frame << ": " << shadowed() << " for " << lit << "." << std::endl;
        success = false;
      }
    }
    cube->SetPropertyKeys(nullptr);
    renderer->RemoveActor(hidden);
    check("Without the hidden assembly", lit);
  }

  // The opaque part of an assembly with a translucent part still casts its shadow.
  {
    vtkNew<vtkCubeSource> glassSource;
    glassSource->SetCenter(1.5, 1.5, 0.5);
    vtkNew<vtkPolyDataMapper> glassMapper;
    glassMapper->SetInputConnection(glassSource->GetOutputPort());
    vtkNew<vtkActor> glass;
    glass->SetMapper(glassMapper);
    glass->GetProperty()->SetOpacity(0.5);
    vtkNew<vtkAssembly> group;
    group->AddPart(cube);
    group->AddPart(glass);
    renderer->RemoveActor(cube);
    renderer->AddActor(group);
    if (shadowed() > 0.25 * lit)
    {
      std::cerr << "The opaque part of an assembly with a translucent part casts no shadow: "
                << shadowed() << " for " << lit << "." << std::endl;
      success = false;
    }
    // A translucent image is a part that casts no shadow: far away, it does not stretch the maps of
    // the assembly, nor when the keys of the assembly, which it gives its parts, ask it to cast
    // shadows.
    vtkNew<vtkInformation> castKeys;
    castKeys->Set(vtkProp::SHADOW_OCCLUDER(), 1);
    vtkSmartPointer<vtkImageActor> farImage = ::MakeFarImage();
    auto checkFarGlass = [&](vtkProp* assembly, const std::string& name)
    {
      if (auto* asAssembly = vtkAssembly::SafeDownCast(assembly))
      {
        asAssembly->AddPart(farImage);
      }
      else
      {
        vtkPropAssembly::SafeDownCast(assembly)->AddPart(farImage);
      }
      for (vtkInformation* keys : { static_cast<vtkInformation*>(nullptr), castKeys.Get() })
      {
        assembly->SetPropertyKeys(keys);
        for (int frame = 0; frame < 2; ++frame)
        {
          if (shadowed() > 0.25 * lit)
          {
            std::cerr << "A far translucent image in the " << name
                      << " erases the shadow of its opaque part" << (keys ? " with a key of 1" : "")
                      << " in frame " << frame << ": " << shadowed() << " for " << lit << "."
                      << std::endl;
            success = false;
          }
        }
      }
      assembly->SetPropertyKeys(nullptr);
      if (auto* asAssembly = vtkAssembly::SafeDownCast(assembly))
      {
        asAssembly->RemovePart(farImage);
      }
      else
      {
        vtkPropAssembly::SafeDownCast(assembly)->RemovePart(farImage);
      }
    };
    checkFarGlass(group, "vtkAssembly");

    // The keys of an assembly decide from the first frame after they change, before the assembly
    // gives them to its parts as it draws them. The plane casts no shadow: the cube in the
    // assembly is the only prop that can.
    vtkNew<vtkInformation> noShadows;
    noShadows->Set(vtkProp::SHADOW_OCCLUDER(), 0);
    auto checkKeyChanges = [&](vtkProp* assembly, const std::string& name)
    {
      ground->SetPropertyKeys(noShadows);
      assembly->SetPropertyKeys(noShadows);
      shadowed();
      struct Step
      {
        vtkInformation* Keys;
        bool Casts;
        const char* Change;
      };
      const std::array<Step, 3> steps = { { { nullptr, true, "are removed" },
        { noShadows.Get(), false, "turn shadows off" },
        { castKeys.Get(), true, "ask for them" } } };
      for (const auto& step : steps)
      {
        assembly->SetPropertyKeys(step.Keys);
        const double value = shadowed();
        if (step.Casts ? value > 0.25 * lit : std::abs(value - lit) > 3.0)
        {
          std::cerr << "The " << name << " " << (step.Casts ? "casts no" : "casts a")
                    << " shadow in the first frame after its keys " << step.Change << ": " << value
                    << " for " << lit << "." << std::endl;
          success = false;
        }
      }
      assembly->SetPropertyKeys(nullptr);
      ground->SetPropertyKeys(nullptr);
    };
    checkKeyChanges(group, "vtkAssembly");
    renderer->RemoveActor(group);

    // The parts of a vtkPropAssembly cast their shadows too, under the same rules.
    vtkNew<vtkPropAssembly> props;
    props->AddPart(cube);
    props->AddPart(glass);
    renderer->AddActor(props);
    if (shadowed() > 0.25 * lit)
    {
      std::cerr << "The cube in a vtkPropAssembly casts no shadow: " << shadowed() << " for " << lit
                << "." << std::endl;
      success = false;
    }
    checkFarGlass(props, "vtkPropAssembly");
    checkKeyChanges(props, "vtkPropAssembly");
    renderer->RemoveActor(props);

    // An assembly of translucent parts casts their translucent shadows: the two faces of the white
    // glass of opacity 0.5 that the light crosses let a quarter of it through to the plane, around
    // x = 0.75. Its keys
    // can turn them off, and the renderer then draws no shadows when it is the only prop that
    // could.
    vtkNew<vtkAssembly> glassOnly;
    glassOnly->AddPart(glass);
    renderer->AddActor(glassOnly);
    renderer->AddActor(cube);
    cube->SetPropertyKeys(noShadows);
    const double behindGlass = ::Probe(window, renderer, 0.75, 1.5, 0.0);
    if (std::abs(behindGlass - 0.25 * lit) > 8.0)
    {
      std::cerr << "An assembly of translucent parts lets " << behindGlass << " of the light "
                << lit << " through instead of a quarter of it." << std::endl;
      success = false;
    }
    ground->SetPropertyKeys(noShadows);
    if (!bakerReportsShadows())
    {
      std::cerr << "The renderer draws no shadows for an assembly of translucent parts."
                << std::endl;
      success = false;
    }
    glassOnly->SetPropertyKeys(noShadows);
    if (bakerReportsShadows())
    {
      std::cerr << "An assembly of translucent parts whose keys turn shadows off makes the "
                   "renderer draw them."
                << std::endl;
      success = false;
    }
    glassOnly->SetPropertyKeys(nullptr);
    cube->SetPropertyKeys(nullptr);
    if (!bakerReportsShadows())
    {
      std::cerr << "The renderer draws no shadows for a cube that casts them." << std::endl;
      success = false;
    }
    ground->SetPropertyKeys(nullptr);
    renderer->RemoveActor(glassOnly);
    check("Without the assembly", lit);
  }

  // A model transform of the camera that scales x: the lights shine through it as normals, so
  // the frame is the one of the props scaled instead, with the light where it then shines from.
  {
    auto captureFrame = [&]()
    {
      window->Render();
      vtkNew<vtkUnsignedCharArray> pixels;
      window->GetRGBACharPixelData(0, 0, 299, 299, 0, pixels);
      return std::vector<unsigned char>(
        pixels->GetPointer(0), pixels->GetPointer(0) + pixels->GetNumberOfValues());
    };
    vtkNew<vtkTransform> stretch;
    stretch->Scale(2.0, 1.0, 1.0);
    camera->SetModelTransformMatrix(stretch->GetMatrix());
    const std::vector<unsigned char> stretchedView = captureFrame();
    vtkNew<vtkMatrix4x4> identityMatrix;
    camera->SetModelTransformMatrix(identityMatrix);
    ground->SetScale(2.0, 1.0, 1.0);
    cube->SetScale(2.0, 1.0, 1.0);
    light->SetPosition(0.5, 0.0, 2.0);
    const std::vector<unsigned char> stretchedProps = captureFrame();
    // The two frames rasterize the edges of the cube a little differently: compare the shadowed
    // area, the pixels that are nearly black.
    auto darkPixels = [](const std::vector<unsigned char>& frame)
    {
      int count = 0;
      for (std::size_t i = 0; i + 2 < frame.size(); i += 4)
      {
        count += (frame[i] < 40 && frame[i + 1] < 40 && frame[i + 2] < 40) ? 1 : 0;
      }
      return count;
    };
    const int viewDark = darkPixels(stretchedView);
    const int propsDark = darkPixels(stretchedProps);
    if (propsDark < 500 || std::abs(viewDark - propsDark) > propsDark / 50)
    {
      std::cerr << "The shadow of a scaling model transform of the camera covers " << viewDark
                << " pixels, and " << propsDark << " with the props scaled instead." << std::endl;
      success = false;
    }
    ground->SetScale(1.0, 1.0, 1.0);
    cube->SetScale(1.0, 1.0, 1.0);
    light->SetPosition(1.0, 0.0, 2.0);
    check("Without the scale", lit);
  }

  // A spot light seen through a model transform of the camera that scales x: the light tests its
  // cone in view coordinates, where the narrow cone still reaches the small cube. The frame must
  // match the one of the props scaled instead.
  {
    // The pixels that the spot light lights, and its shadow darkens.
    auto darkPixels = [&]()
    {
      auto capture = [&]()
      {
        window->Render();
        vtkNew<vtkUnsignedCharArray> pixels;
        window->GetRGBACharPixelData(0, 0, 299, 299, 0, pixels);
        return std::vector<unsigned char>(
          pixels->GetPointer(0), pixels->GetPointer(0) + pixels->GetNumberOfValues());
      };
      renderer->UseShadowsOff();
      const std::vector<unsigned char> unshadowedFrame = capture();
      renderer->UseShadowsOn();
      const std::vector<unsigned char> shadowedFrame = capture();
      int count = 0;
      for (std::size_t i = 0; i + 2 < shadowedFrame.size(); i += 4)
      {
        count += (unshadowedFrame[i] > 100 && shadowedFrame[i] < 40) ? 1 : 0;
      }
      return count;
    };
    // One unit below the light, the cone of 24 degrees is 0.45 wide: the small cube at x = 0.8 is
    // outside of it in world coordinates, and inside in view coordinates, at x = 0.32. Its shadow
    // falls around x = 1.3 in view coordinates, on a plane wider than the test plane.
    vtkNew<vtkCubeSource> smallSource;
    smallSource->SetCenter(0.8, 0.0, 3.0);
    smallSource->SetXLength(0.2);
    smallSource->SetYLength(0.2);
    smallSource->SetZLength(0.2);
    vtkNew<vtkPolyDataMapper> smallMapper;
    smallMapper->SetInputConnection(smallSource->GetOutputPort());
    vtkNew<vtkActor> small;
    small->SetMapper(smallMapper);
    vtkNew<vtkPlaneSource> wideSource;
    wideSource->SetOrigin(-6.0, -2.0, 0.0);
    wideSource->SetPoint1(6.0, -2.0, 0.0);
    wideSource->SetPoint2(-6.0, 2.0, 0.0);
    vtkNew<vtkPolyDataMapper> wideMapper;
    wideMapper->SetInputConnection(wideSource->GetOutputPort());
    vtkNew<vtkActor> wide;
    wide->SetMapper(wideMapper);
    cube->VisibilityOff();
    ground->VisibilityOff();
    renderer->AddActor(small);
    renderer->AddActor(wide);
    light->SetPositional(true);
    light->SetPosition(0.0, 0.0, 4.0);
    light->SetFocalPoint(0.0, 0.0, 0.0);
    light->SetConeAngle(24.0);
    vtkNew<vtkTransform> squeeze;
    squeeze->Scale(0.4, 1.0, 1.0);
    camera->SetModelTransformMatrix(squeeze->GetMatrix());
    const int viewDark = darkPixels();
    vtkNew<vtkMatrix4x4> unit;
    camera->SetModelTransformMatrix(unit);
    for (vtkProp3D* prop : { static_cast<vtkProp3D*>(wide), static_cast<vtkProp3D*>(small) })
    {
      prop->SetScale(0.4, 1.0, 1.0);
    }
    const int propsDark = darkPixels();
    if (propsDark < 50 || std::abs(viewDark - propsDark) > propsDark / 10 + 5)
    {
      std::cerr << "The shadow of a spot light through a scaling model transform covers "
                << viewDark << " pixels, and " << propsDark << " with the props scaled instead."
                << std::endl;
      success = false;
    }
    renderer->RemoveActor(small);
    renderer->RemoveActor(wide);
    ground->VisibilityOn();
    cube->VisibilityOn();
    light->SetPositional(false);
    light->SetPosition(1.0, 0.0, 2.0);
    light->SetFocalPoint(0.0, 0.0, 0.0);
    check("After the scaled spot light", lit);
  }

  // Two lights, one, then two again while shadows are turned off and on: the scene bind group
  // must bind every light of the light buffer.
  {
    vtkNew<vtkLight> fill;
    fill->SetLightTypeToHeadlight();
    fill->SetIntensity(0.5);
    light->SetIntensity(0.2);
    // The diffuse lighting of the plane adds up: with one light, the bound range of the light
    // buffer cannot miss a light.
    const double byLight = unshadowed();
    renderer->RemoveLight(light);
    renderer->AddLight(fill);
    const double byFill = unshadowed();
    renderer->AddLight(light);
    const double both = byLight + byFill;
    if (std::abs(unshadowed() - both) > 4.0)
    {
      std::cerr << "Two lights do not light the plane as the sum of each: " << unshadowed()
                << " for " << both << "." << std::endl;
      success = false;
    }
    // In one frame, one light less and no shadows, which creates the scene bind group again.
    renderer->RemoveLight(fill);
    renderer->UseShadowsOff();
    window->Render();
    renderer->AddLight(fill);
    for (int frame = 0; frame < 2; ++frame)
    {
      if (std::abs(unshadowed() - both) > 4.0)
      {
        std::cerr << "A light added back after the shadows were turned off does not light: "
                  << unshadowed() << " for " << both << "." << std::endl;
        success = false;
      }
    }
    renderer->RemoveLight(fill);
    light->SetIntensity(1.0);
    renderer->UseShadowsOn();
    check("After the light count changes", lit);
  }

  // Only the first 64 lights that are on cast shadows: a light after them casts none, and the
  // renderer then draws no shadows at all.
  {
    renderer->RemoveLight(light);
    std::vector<vtkSmartPointer<vtkLight>> unlit;
    for (int i = 0; i < 64; ++i)
    {
      auto extra = vtkSmartPointer<vtkLight>::New();
      extra->SetLightTypeToHeadlight();
      extra->SetIntensity(0.0);
      renderer->AddLight(extra);
      unlit.push_back(extra);
    }
    renderer->AddLight(light);
    if (std::abs(shadowed() - lit) > 3.0)
    {
      std::cerr << "The 65th light casts a shadow: " << shadowed() << " for " << lit << "."
                << std::endl;
      success = false;
    }
    for (auto& extra : unlit)
    {
      renderer->RemoveLight(extra);
    }
    check("Without the 64 lights before", lit);
  }

  // A composite prop with a translucent block is drawn into the transparency buffers, which the
  // shadow maps must leave alone: the frame is the same when nothing changes.
  vtkNew<vtkCubeSource> firstBlock;
  firstBlock->SetCenter(-1.2, -1.2, 1.0);
  firstBlock->Update();
  vtkNew<vtkCubeSource> secondBlock;
  secondBlock->SetCenter(1.2, -1.2, 1.0);
  secondBlock->Update();
  vtkNew<vtkMultiBlockDataSet> blocks;
  blocks->SetBlock(0, firstBlock->GetOutput());
  blocks->SetBlock(1, secondBlock->GetOutput());
  vtkNew<vtkCompositeDataDisplayAttributes> attributes;
  attributes->SetBlockOpacity(secondBlock->GetOutput(), 0.5);
  vtkNew<vtkCompositePolyDataMapper> compositeMapper;
  compositeMapper->SetInputDataObject(blocks);
  compositeMapper->SetCompositeDataDisplayAttributes(attributes);
  vtkNew<vtkActor> composite;
  composite->SetMapper(compositeMapper);
  renderer->AddActor(composite);
  wgpuRenderer->SetShadowMapResolution(256);
  auto capture = [&]()
  {
    window->Render();
    vtkNew<vtkUnsignedCharArray> pixels;
    window->GetRGBACharPixelData(0, 0, 299, 299, 0, pixels);
    return std::vector<unsigned char>(
      pixels->GetPointer(0), pixels->GetPointer(0) + pixels->GetNumberOfValues());
  };
  capture();
  const std::vector<unsigned char> firstFrame = capture();
  // The maps are drawn again in the next frame, and not in the one after.
  renderer->GetLights()->Modified();
  if (capture() != firstFrame || capture() != firstFrame)
  {
    std::cerr << "The frame changes while a prop with a translucent block is in the scene."
              << std::endl;
    success = false;
  }
  check("With a prop that has a translucent block", lit);
  renderer->RemoveActor(composite);
  wgpuRenderer->SetShadowMapResolution(1024);
  check("Without the prop that has a translucent block", lit);

  // Selecting props leaves the shadows as they are.
  vtkNew<vtkHardwareSelector> selector;
  selector->SetRenderer(renderer);
  selector->SetArea(0, 0, 299, 299);
  selector->SetFieldAssociation(vtkDataObject::FIELD_ASSOCIATION_CELLS);
  vtkSmartPointer<vtkSelection> selection = vtkSmartPointer<vtkSelection>::Take(selector->Select());
  if (!selection || selection->GetNumberOfNodes() != 2)
  {
    std::cerr << "The selection did not find the plane and the cube: "
              << (selection ? selection->GetNumberOfNodes() : 0) << " nodes." << std::endl;
    success = false;
  }
  check("After a selection", lit);

  // Physically based shading takes the shadows too.
  ground->GetProperty()->SetInterpolationToPBR();
  cube->GetProperty()->SetInterpolationToPBR();
  renderer->UseShadowsOff();
  const double litPBR = unshadowed();
  renderer->UseShadowsOn();
  check("Physically based shading", litPBR);
  ground->GetProperty()->SetInterpolationToGouraud();
  cube->GetProperty()->SetInterpolationToGouraud();

  // The props are drawn by render passes.
  vtkNew<vtkLightsPass> lights;
  vtkNew<vtkOpaquePass> opaque;
  vtkNew<vtkRenderPassCollection> passes;
  passes->AddItem(lights);
  passes->AddItem(opaque);
  vtkNew<vtkSequencePass> sequence;
  sequence->SetPasses(passes);
  vtkNew<vtkCameraPass> cameraPass;
  cameraPass->SetDelegatePass(sequence);
  vtkNew<vtkToneMappingPass> toneMapping;
  toneMapping->SetToneMappingType(vtkToneMappingPass::Clamp);
  toneMapping->SetDelegatePass(cameraPass);
  renderer->SetPass(toneMapping);
  check("Inside a tone mapping pass", lit);
  toneMapping->ReleaseGraphicsResources(window);
  renderer->SetPass(nullptr);
  check("Without the tone mapping pass", lit);

  // A shadow map pass asks for shadows itself, without UseShadows and without its baker in the
  // chain, which the WebGPU renderer does not need.
  renderer->UseShadowsOff();
  vtkNew<vtkShadowMapPass> shadowPass;
  vtkNew<vtkCameraPass> shadowCamera;
  shadowCamera->SetDelegatePass(shadowPass);
  renderer->SetPass(shadowCamera);
  check("Shadow map pass alone", lit);
  shadowPass->GetShadowMapBakerPass()->SetResolution(128);
  check("Shadow map pass alone, 128 texels", lit);
  renderer->SetPass(nullptr);
  if (std::abs(shadowed() - lit) > 3.0)
  {
    std::cerr << "The shadows remain without the shadow map pass." << std::endl;
    success = false;
  }
  shadowPass->ReleaseGraphicsResources(window);

  // Props that draw no depth with the opaque geometry, or nothing at all: far away, they do not
  // stretch the maps, and alone, they cast no shadows. A volume, a compute point cloud, a
  // translucent image, an actor that lost its mapper and keeps its bounds, and an empty actor.
  renderer->UseShadowsOn();
  {
    vtkNew<FarVolumeMapper> volumeMapper;
    vtkNew<vtkVolume> volume;
    volume->SetMapper(volumeMapper);

    vtkNew<vtkPoints> cloudPoints;
    cloudPoints->InsertNextPoint(1199.5, -0.5, 0.5);
    cloudPoints->InsertNextPoint(1200.5, 0.5, 1.5);
    vtkNew<vtkPolyData> cloud;
    cloud->SetPoints(cloudPoints);
    vtkNew<vtkWebGPUComputePointCloudMapper> cloudMapper;
    cloudMapper->SetInputData(cloud);
    vtkNew<vtkActor> cloudActor;
    cloudActor->SetMapper(cloudMapper);

    vtkSmartPointer<vtkImageActor> farImage = ::MakeFarImage();

    vtkNew<vtkCubeSource> farCubeSource;
    farCubeSource->SetCenter(1200.0, 0.0, 1.0);
    vtkNew<vtkPolyDataMapper> farCubeMapper;
    farCubeMapper->SetInputConnection(farCubeSource->GetOutputPort());
    vtkNew<vtkActor> mapperless;
    mapperless->SetMapper(farCubeMapper);

    vtkNew<vtkPolyData> nothing;
    vtkNew<vtkPolyDataMapper> emptyMapper;
    emptyMapper->SetInputData(nothing);
    vtkNew<vtkActor> empty;
    empty->SetMapper(emptyMapper);

    vtkNew<vtkInformation> noShadows;
    noShadows->Set(vtkProp::SHADOW_OCCLUDER(), 0);
    const std::array<std::pair<vtkProp*, std::string>, 5> farProps = { { { volume, "volume" },
      { cloudActor, "compute point cloud" }, { farImage, "translucent image" },
      { mapperless, "actor without a mapper" }, { empty, "empty actor" } } };
    for (const auto& far : farProps)
    {
      renderer->AddViewProp(far.first);
      if (far.first == mapperless)
      {
        // The actor draws the far cube once, then loses its mapper.
        window->Render();
        mapperless->SetMapper(nullptr);
      }
      for (int frame = 0; frame < 2; ++frame)
      {
        if (shadowed() > 0.25 * lit)
        {
          std::cerr << "A far " << far.second << " erases the shadow of the cube in frame " << frame
                    << ": " << shadowed() << " for " << lit << "." << std::endl;
          success = false;
        }
      }
      ground->SetPropertyKeys(noShadows);
      cube->SetPropertyKeys(noShadows);
      if (bakerReportsShadows())
      {
        std::cerr << "The renderer draws shadows for the far " << far.second << " alone."
                  << std::endl;
        success = false;
      }
      ground->SetPropertyKeys(nullptr);
      cube->SetPropertyKeys(nullptr);
      renderer->RemoveViewProp(far.first);
    }
    check("Without the props that draw no depth", lit);
  }

  // The polydata mappers draw the maps without color attachments, those of the textured quad of an
  // image and of a composite mapper too. An opaque image where the cube is, at z = 1, shadows the
  // plane from x = -1 to 0, and a composite cube as the cube does.
  {
    cube->VisibilityOff();
    vtkNew<vtkImageData> data;
    data->SetDimensions(11, 11, 1);
    data->SetSpacing(0.1, 0.1, 1.0);
    data->SetOrigin(-0.5, -0.5, 1.0);
    data->AllocateScalars(VTK_UNSIGNED_CHAR, 1);
    std::fill_n(static_cast<unsigned char*>(data->GetScalarPointer()), 121, 200);
    vtkNew<vtkImageActor> image;
    image->SetInputData(data);
    renderer->AddViewProp(image);
    check("Opaque image", lit);
    renderer->RemoveViewProp(image);
    // The batched polydata mappers of a composite mapper, which always write the fragment depth.
    cubeSource->Update();
    vtkNew<vtkMultiBlockDataSet> cubeBlocks;
    cubeBlocks->SetNumberOfBlocks(1);
    cubeBlocks->SetBlock(0, cubeSource->GetOutput());
    vtkNew<vtkCompositePolyDataMapper> blocksMapper;
    blocksMapper->SetInputDataObject(cubeBlocks);
    vtkNew<vtkActor> compositeCube;
    compositeCube->SetMapper(blocksMapper);
    renderer->AddActor(compositeCube);
    check("Opaque composite", lit);
    renderer->RemoveActor(compositeCube);
    cube->VisibilityOn();
  }

  // Points of 100 pixels, which are 100 texels in the maps, at z = 2 above the center: the light
  // moves their shadow by 1 along -x. Round points and spheres discard the fragments outside their
  // disc in the maps too, which square points keep.
  {
    cube->VisibilityOff();
    vtkNew<vtkPoints> positions;
    positions->InsertNextPoint(0.0, 0.0, 2.0);
    vtkNew<vtkCellArray> vertices;
    vertices->InsertNextCell(1);
    vertices->InsertCellPoint(0);
    vtkNew<vtkPolyData> point;
    point->SetPoints(positions);
    point->SetVerts(vertices);
    vtkNew<vtkPolyDataMapper> pointMapper;
    pointMapper->SetInputData(point);
    vtkNew<vtkActor> pointActor;
    pointActor->SetMapper(pointMapper);
    pointActor->GetProperty()->SetPointSize(100.0);
    renderer->AddActor(pointActor);
    // The distance from the center of the shadow at which the plane is lit, along a direction
    // away from the point, which the camera sees around the center of the plane.
    auto extent = [&](double dx, double dy)
    {
      double distance = 0.0;
      while (distance < 1.0 &&
        ::Probe(window, renderer, -1.0 + distance * dx, distance * dy, 0.0, false) < 0.5 * lit)
      {
        distance += 0.005;
      }
      return distance;
    };
    struct Shape
    {
      const char* Name;
      bool Spheres;
      vtkProperty::Point2DShapeType Shape;
      bool Round;
    };
    for (const Shape& shape :
      { Shape{ "Square points", false, vtkProperty::Point2DShapeType::Square, false },
        Shape{ "Round points", false, vtkProperty::Point2DShapeType::Round, true },
        Shape{ "Points as spheres", true, vtkProperty::Point2DShapeType::Square, true } })
    {
      pointActor->GetProperty()->SetRenderPointsAsSpheres(shape.Spheres);
      pointActor->GetProperty()->SetPoint2DShape(shape.Shape);
      const double center = shadowed();
      const double halfWidth = extent(-1.0, 0.0);
      const double halfHeight = extent(0.0, 1.0);
      // Inside the square around the disc, outside the disc.
      const double corner =
        ::Probe(window, renderer, -1.0 - 0.8 * halfWidth, 0.8 * halfHeight, 0.0, /*render=*/false);
      const bool cornerShadowed = corner < 0.5 * lit;
      if (center > 0.25 * lit || halfWidth < 0.1 || halfHeight < 0.1 ||
        cornerShadowed == shape.Round)
      {
        std::cerr << shape.Name << ": the plane is " << center << " under the point, its shadow "
                  << halfWidth << " by " << halfHeight << " from there, and " << corner
                  << " in a corner of the shadow, for " << lit << " without shadows." << std::endl;
        success = false;
      }
    }
    renderer->RemoveActor(pointActor);
    cube->VisibilityOn();
  }

  // A mapper that the maps do not know draws into them after the polydata mappers, with the color
  // and selector attachments that its pipelines expect. Its cube, at y = 1.2, shadows the plane
  // there, and the cube of the polydata mapper keeps its shadow.
  {
    vtkNew<DelegatingMapper> unknownMapper;
    unknownMapper->Delegate->SetInputConnection(cubeSource->GetOutputPort());
    vtkNew<vtkActor> unknown;
    unknown->SetMapper(unknownMapper);
    unknown->SetPosition(0.0, 1.2, 0.0);
    renderer->AddActor(unknown);
    check("Next to a mapper that the maps do not know", lit);
    const double unknownShadow = ::Probe(window, renderer, -0.9, 1.2, 0.0, /*render=*/false);
    if (unknownShadow > 0.25 * lit)
    {
      std::cerr << "A mapper that the maps do not know casts no shadow: " << unknownShadow
                << " for " << lit << " without shadows." << std::endl;
      success = false;
    }
    cube->VisibilityOff();
    const double alone = ::Probe(window, renderer, -0.9, 1.2, 0.0);
    if (alone > 0.25 * lit)
    {
      std::cerr << "A mapper that the maps do not know casts no shadow alone: " << alone << " for "
                << lit << " without shadows." << std::endl;
      success = false;
    }
    cube->VisibilityOn();
    renderer->RemoveActor(unknown);
    check("Without the mapper that the maps do not know", lit);

    // A subclass of the polydata mapper keeps its shader code in the maps: the cube of a mapper
    // that discards its fragments casts no shadow, without clipping planes too.
    vtkNew<DiscardingMapper> discardingMapper;
    discardingMapper->SetInputConnection(cubeSource->GetOutputPort());
    vtkNew<vtkActor> discarded;
    discarded->SetMapper(discardingMapper);
    renderer->AddActor(discarded);
    cube->VisibilityOff();
    const double behindDiscarded = shadowed();
    if (std::abs(behindDiscarded - lit) > 3.0)
    {
      std::cerr << "A cube whose mapper discards its fragments casts a shadow: " << behindDiscarded
                << " for " << lit << " without shadows." << std::endl;
      success = false;
    }
    cube->VisibilityOn();
    renderer->RemoveActor(discarded);
    check("Without the mapper that discards its fragments", lit);

    // The mapper of a subclass builds no pipelines for the maps, which leave out shader
    // replacements that its own may need: its shaders would not compile without the colors that
    // declare the variable. Its cube casts its shadow with the pipelines of the frame, with a
    // clipping plane that cuts nothing too.
    vtkNew<DependentMapper> dependentMapper;
    dependentMapper->SetInputConnection(cubeSource->GetOutputPort());
    vtkNew<vtkActor> dependent;
    dependent->SetMapper(dependentMapper);
    renderer->AddActor(dependent);
    cube->VisibilityOff();
    check("Cube of a mapper whose shader replacements depend on one another", lit);
    vtkNew<vtkPlane> wholeCube;
    wholeCube->SetOrigin(0.0, 0.0, -10.0);
    wholeCube->SetNormal(0.0, 0.0, 1.0);
    dependentMapper->AddClippingPlane(wholeCube);
    check("Cube of such a mapper with a clipping plane", lit);
    cube->VisibilityOn();
    renderer->RemoveActor(dependent);
    check("Without the mapper whose shader replacements depend on one another", lit);
  }

  // The maps are drawn again when what casts shadows changes, not when only the camera moves, nor
  // when the light changes its color, its intensity or its shadow attenuation. That holds for the
  // parts of an assembly too, which the assembly modifies whenever it places them.
  auto counted = vtkSmartPointer<CountingActor>::New();
  counted->SetMapper(cubeMapper);
  double cameraPosition[3];
  camera->GetPosition(cameraPosition);
  // The draws of the counted cube in a frame in which the camera turns.
  auto drawsInFrame = [&](bool redrawMaps)
  {
    camera->Azimuth(2.0);
    if (redrawMaps)
    {
      renderer->GetLights()->Modified();
    }
    const int before = counted->Draws;
    window->Render();
    return counted->Draws - before;
  };
  // The draws in a frame in which only the camera moves, which must be fewer than in a frame that
  // draws the maps again.
  auto checkCameraOnly = [&](const std::string& name)
  {
    drawsInFrame(false);
    const int moved = drawsInFrame(false);
    const int redrawn = drawsInFrame(true);
    if (redrawn <= moved)
    {
      std::cerr << name << ": the maps are drawn again when only the camera moves (" << moved
                << " draws, " << redrawn << " when the light is modified)." << std::endl;
      success = false;
    }
    return moved;
  };
  // A change that has to draw the maps again.
  auto checkRedraws = [&](const std::string& name, int moved)
  {
    if (drawsInFrame(false) <= moved)
    {
      std::cerr << name << ": the maps are not drawn again." << std::endl;
      success = false;
    }
  };
  {
    cube->VisibilityOff();
    renderer->AddActor(counted);
    const int moved = checkCameraOnly("A prop");
    light->SetIntensity(0.5);
    light->SetColor(1.0, 0.5, 0.5);
    light->SetShadowAttenuation(0.5);
    if (drawsInFrame(false) != moved)
    {
      std::cerr << "The maps are drawn again when the color, the intensity or the shadow "
                   "attenuation of the light changes."
                << std::endl;
      success = false;
    }
    light->SetIntensity(1.0);
    light->SetColor(1.0, 1.0, 1.0);
    light->SetShadowAttenuation(1.0);
    renderer->RemoveActor(counted);

    vtkNew<vtkAssembly> group;
    group->AddPart(counted);
    renderer->AddActor(group);
    const int movedInGroup = checkCameraOnly("A part of a vtkAssembly");
    counted->SetPosition(0.1, 0.0, 0.0);
    checkRedraws("A part of a vtkAssembly that moves", movedInGroup);
    counted->SetPosition(0.0, 0.0, 0.0);
    drawsInFrame(false);
    group->SetPosition(0.1, 0.0, 0.0);
    checkRedraws("A vtkAssembly that moves", movedInGroup);
    group->SetPosition(0.0, 0.0, 0.0);
    drawsInFrame(false);
    counted->GetProperty()->SetRepresentationToWireframe();
    checkRedraws("A part of a vtkAssembly drawn as a wireframe", movedInGroup);
    counted->GetProperty()->SetRepresentationToSurface();
    renderer->RemoveActor(group);
    group->RemovePart(counted);

    vtkNew<vtkPropAssembly> props;
    props->AddPart(counted);
    renderer->AddActor(props);
    const int movedInProps = checkCameraOnly("A part of a vtkPropAssembly");
    counted->SetPosition(0.1, 0.0, 0.0);
    checkRedraws("A part of a vtkPropAssembly that moves", movedInProps);
    counted->SetPosition(0.0, 0.0, 0.0);
    renderer->RemoveActor(props);
    props->RemovePart(counted);

    // A vtkPropAssembly in another one places its parts with their own matrices. The actor is a
    // new one: an actor that an assembly placed with a matrix goes back to the place it had then
    // whenever an assembly places it with none.
    counted = vtkSmartPointer<CountingActor>::New();
    counted->SetMapper(cubeMapper);
    vtkNew<vtkPropAssembly> outerProps;
    vtkNew<vtkPropAssembly> innerProps;
    innerProps->AddPart(counted);
    outerProps->AddPart(innerProps);
    renderer->AddActor(outerProps);
    const int movedNested = checkCameraOnly("A part of nested vtkPropAssembly objects");
    counted->SetPosition(0.1, 0.0, 0.0);
    checkRedraws("A part of nested vtkPropAssembly objects that moves", movedNested);
    counted->SetPosition(0.0, 0.0, 0.0);
    renderer->RemoveActor(outerProps);
    innerProps->RemovePart(counted);

    // The parts that cast no shadows, such as a volume, do not draw the maps again either, though
    // the assembly modifies them too.
    vtkNew<FarVolumeMapper> partVolumeMapper;
    vtkNew<vtkVolume> partVolume;
    partVolume->SetMapper(partVolumeMapper);
    vtkNew<vtkAssembly> mixedGroup;
    mixedGroup->AddPart(counted);
    mixedGroup->AddPart(partVolume);
    renderer->AddActor(mixedGroup);
    checkCameraOnly("A part of a vtkAssembly with a volume");
    renderer->RemoveActor(mixedGroup);
    mixedGroup->RemovePart(counted);
    cube->VisibilityOn();
    camera->SetPosition(cameraPosition);
    camera->SetViewUp(0.0, 1.0, 0.0);
    camera->SetClippingRange(1.0, 20.0);
    check("After the camera turned", lit);
  }

  // The texels of opacity 0 of a texture that vtkTexture::IsTranslucent() finds opaque, without
  // interpolation, cut holes in the quad and in its shadow, as in the OpenGL backend. The quad
  // floats at z = 2: the left half, transparent, would shadow the plane around x = -1.25, and the
  // right half, opaque, shadows it around x = -0.75.
  {
    vtkNew<vtkPlaneSource> quadSource;
    quadSource->SetOrigin(-0.5, -0.5, 2.0);
    quadSource->SetPoint1(0.5, -0.5, 2.0);
    quadSource->SetPoint2(-0.5, 0.5, 2.0);
    vtkNew<vtkImageData> cutoutImage;
    cutoutImage->SetDimensions(2, 2, 1);
    cutoutImage->AllocateScalars(VTK_UNSIGNED_CHAR, 4);
    auto* texels = static_cast<unsigned char*>(cutoutImage->GetScalarPointer());
    // Two rows of a transparent texel and an opaque one.
    const unsigned char rgba[16] = { 255, 255, 255, 0, 255, 255, 255, 255, 255, 255, 255, 0, 255,
      255, 255, 255 };
    std::copy_n(rgba, 16, texels);
    vtkNew<vtkTexture> cutout;
    cutout->SetInputData(cutoutImage);
    cutout->InterpolateOff();
    vtkNew<vtkPolyDataMapper> quadMapper;
    quadMapper->SetInputConnection(quadSource->GetOutputPort());
    vtkNew<vtkActor> quad;
    quad->SetMapper(quadMapper);
    quad->SetTexture(cutout);
    cube->VisibilityOff();
    renderer->AddActor(quad);
    if (quad->HasTranslucentPolygonalGeometry())
    {
      std::cerr << "The quad with a cutout texture is translucent." << std::endl;
      success = false;
    }
    const double underHole = ::Probe(window, renderer, -1.25, 0.0, 0.0);
    const double underQuad = ::Probe(window, renderer, -0.75, 0.0, 0.0, /*render=*/false);
    if (std::abs(underHole - lit) > 3.0 || underQuad > 0.25 * lit)
    {
      std::cerr << "A quad with a cutout texture: the plane is " << underHole
                << " under its transparent half and " << underQuad << " under its opaque half, for "
                << lit << " without shadows." << std::endl;
      success = false;
    }
    // The shadow follows the image of the texture, modified in place: the halves swap.
    texels[3] = texels[11] = 255;
    texels[7] = texels[15] = 0;
    cutoutImage->Modified();
    const double underLeft = ::Probe(window, renderer, -1.25, 0.0, 0.0);
    const double underRight = ::Probe(window, renderer, -0.75, 0.0, 0.0, /*render=*/false);
    if (underLeft > 0.25 * lit || std::abs(underRight - lit) > 3.0)
    {
      std::cerr << "A quad whose cutout texture swaps its halves: the plane is " << underLeft
                << " under its opaque half and " << underRight
                << " under its transparent half, for " << lit << " without shadows." << std::endl;
      success = false;
    }
    // So does the only color texture of its property, which the shaders sample in its place, and
    // whose image changes in place too.
    quad->SetTexture(nullptr);
    quad->GetProperty()->SetTexture("color", cutout);
    for (const bool leftOpaque : { true, false })
    {
      texels[3] = texels[11] = leftOpaque ? 255 : 0;
      texels[7] = texels[15] = leftOpaque ? 0 : 255;
      cutoutImage->Modified();
      const double left = ::Probe(window, renderer, -1.25, 0.0, 0.0);
      const double right = ::Probe(window, renderer, -0.75, 0.0, 0.0, /*render=*/false);
      const double opaqueSide = leftOpaque ? left : right;
      const double transparentSide = leftOpaque ? right : left;
      if (opaqueSide > 0.25 * lit || std::abs(transparentSide - lit) > 3.0)
      {
        std::cerr << "A quad with a cutout color texture on its property: the plane is "
                  << opaqueSide << " under its opaque half and " << transparentSide
                  << " under its transparent half, for " << lit << " without shadows." << std::endl;
        success = false;
      }
    }
    quad->GetProperty()->RemoveAllTextures();
    renderer->RemoveActor(quad);

    // A glyph takes its colors from its instance, not from the texture of its actor, which cuts no
    // holes in it, nor in its shadow.
    vtkNew<vtkPoints> quadPoint;
    quadPoint->InsertNextPoint(0.0, 0.0, 2.0);
    vtkNew<vtkPolyData> quadPoints;
    quadPoints->SetPoints(quadPoint);
    vtkNew<vtkPlaneSource> glyphQuad;
    glyphQuad->SetOrigin(-0.5, -0.5, 0.0);
    glyphQuad->SetPoint1(0.5, -0.5, 0.0);
    glyphQuad->SetPoint2(-0.5, 0.5, 0.0);
    vtkNew<vtkGlyph3DMapper> quadGlyphMapper;
    quadGlyphMapper->SetInputData(quadPoints);
    quadGlyphMapper->SetSourceConnection(glyphQuad->GetOutputPort());
    quadGlyphMapper->OrientOff();
    quadGlyphMapper->ScalingOff();
    vtkNew<vtkActor> quadGlyph;
    quadGlyph->SetMapper(quadGlyphMapper);
    quadGlyph->SetTexture(cutout);
    renderer->AddActor(quadGlyph);
    const double underGlyphLeft = ::Probe(window, renderer, -1.25, 0.0, 0.0);
    const double underGlyphRight = ::Probe(window, renderer, -0.75, 0.0, 0.0, /*render=*/false);
    if (underGlyphLeft > 0.25 * lit || underGlyphRight > 0.25 * lit)
    {
      std::cerr << "A glyph with a cutout texture on its actor: the plane is " << underGlyphLeft
                << " and " << underGlyphRight << " under its halves, for " << lit
                << " without shadows." << std::endl;
      success = false;
    }
    renderer->RemoveActor(quadGlyph);
    cube->VisibilityOn();
    check("Without the quad with a cutout texture", lit);
  }

  // A compute pipeline that moves the cube on the device moves its shadow from the frame it is
  // added in, before the renderer sets it up.
  {
    shadowed();
    shadowed();
    auto* wgpuCubeMapper = vtkWebGPUPolyDataMapper::SafeDownCast(cubeMapper);
    vtkSmartPointer<vtkWebGPUComputeRenderBuffer> positions =
      wgpuCubeMapper->AcquirePointAttributeComputeRenderBuffer(
        vtkWebGPUPolyDataMapper::PointDataAttributes::POINT_POSITIONS, 0, 0, 0, 1);
    vtkNew<vtkWebGPUComputePipeline> movePipeline;
    vtkSmartPointer<vtkWebGPUComputePass> movePass = movePipeline->CreateComputePass();
    movePass->SetShaderSource(::MoveCubeShader);
    movePass->SetShaderEntryPoint("moveCube");
    movePass->AddRenderBuffer(positions);
    movePass->SetWorkgroups(1, 1, 1);
    wgpuRenderer->AddPreRenderComputePipeline(movePipeline);
    // Both in the frame the pipeline is added in.
    const double left = shadowed();
    const double moved = ::Probe(window, renderer, -0.9, 1.2, 0.0, /*render=*/false);
    if (std::abs(left - lit) > 3.0 || moved > 0.25 * lit)
    {
      std::cerr << "In the frame a compute pipeline moves the cube, the plane is " << left
                << " where the cube left and " << moved << " under the cube, for " << lit
                << " without shadows." << std::endl;
      success = false;
    }
    // The pipeline runs in every frame, and moves the cube back and forth: its shadow follows it
    // in each of them, and so does that of a part of an assembly that shares its mapper. The cube,
    // hidden, keeps its place in the renderer.
    int dispatches = 1;
    auto checkFollows = [&](const std::string& name)
    {
      for (int frame = 0; frame < 3; ++frame)
      {
        const bool up = ++dispatches % 2 == 1;
        const double under = ::Probe(window, renderer, -0.9, up ? 1.2 : 0.0, 0.0);
        const double away = ::Probe(window, renderer, -0.9, up ? 0.0 : 1.2, 0.0, /*render=*/false);
        if (under > 0.25 * lit || std::abs(away - lit) > 3.0)
        {
          std::cerr << name << ", dispatch " << dispatches << ": the plane is " << under
                    << " under the cube and " << away << " where it left, for " << lit
                    << " without shadows." << std::endl;
          success = false;
        }
      }
    };
    checkFollows("A cube that a compute pipeline moves");
    vtkNew<vtkActor> movingPart;
    movingPart->SetMapper(cubeMapper);
    vtkNew<vtkAssembly> movingGroup;
    movingGroup->AddPart(movingPart);
    cube->VisibilityOff();
    renderer->AddActor(movingGroup);
    checkFollows("A part of a vtkAssembly that a compute pipeline moves");
    renderer->RemoveActor(movingGroup);
    cube->VisibilityOn();
    // The maps follow the cube while the pipeline runs, and not a prop that it does not move.
    cube->VisibilityOff();
    vtkNew<vtkPolyDataMapper> countedMapper;
    countedMapper->SetInputConnection(cubeSource->GetOutputPort());
    counted->SetMapper(countedMapper);
    renderer->AddActor(counted);
    checkCameraOnly("A prop with a compute pipeline that moves another one");
    // Each frame of the check dispatched the pipeline.
    dispatches += 3;
    renderer->RemoveActor(counted);
    cube->VisibilityOn();

    // Once the pipeline releases its passes, nothing moves the cube, and the maps are not drawn
    // again when only the camera moves, though the application keeps the render buffer. The
    // counted actor shares the mapper of the cube, and stays in the renderer: removing it would
    // release the buffers of the mapper.
    movePipeline->ReleaseResources();
    cube->VisibilityOff();
    counted->SetMapper(cubeMapper);
    renderer->AddActor(counted);
    checkCameraOnly("A prop whose compute pipeline released its passes");
    counted->VisibilityOff();
    cube->VisibilityOn();
    // Nor does the mapper keep the render buffer of the released pass once the application drops
    // it.
    vtkWeakPointer<vtkWebGPUComputeRenderBuffer> releasedPositions = positions.Get();
    movePass = nullptr;
    positions = nullptr;
    if (releasedPositions != nullptr)
    {
      std::cerr << "The polydata mapper keeps the render buffer of a released compute pass."
                << std::endl;
      success = false;
    }

    // A new pipeline moves the cube again, and its shadow follows it in every frame.
    vtkSmartPointer<vtkWebGPUComputeRenderBuffer> newPositions =
      wgpuCubeMapper->AcquirePointAttributeComputeRenderBuffer(
        vtkWebGPUPolyDataMapper::PointDataAttributes::POINT_POSITIONS, 0, 0, 0, 1);
    vtkNew<vtkWebGPUComputePipeline> newPipeline;
    vtkSmartPointer<vtkWebGPUComputePass> newPass = newPipeline->CreateComputePass();
    newPass->SetShaderSource(::MoveCubeShader);
    newPass->SetShaderEntryPoint("moveCube");
    newPass->AddRenderBuffer(newPositions);
    newPass->SetWorkgroups(1, 1, 1);
    wgpuRenderer->AddPreRenderComputePipeline(newPipeline);
    checkFollows("A cube that a new compute pipeline moves");
    newPipeline->ReleaseResources();

    // A pipeline that runs after the renderer draws moves the cube after the maps: they follow it
    // in the next frame, though the pipeline is released before, and nothing else changes.
    vtkSmartPointer<vtkWebGPUComputeRenderBuffer> postPositions =
      wgpuCubeMapper->AcquirePointAttributeComputeRenderBuffer(
        vtkWebGPUPolyDataMapper::PointDataAttributes::POINT_POSITIONS, 0, 0, 0, 1);
    vtkNew<vtkWebGPUComputePipeline> postPipeline;
    vtkSmartPointer<vtkWebGPUComputePass> postPass = postPipeline->CreateComputePass();
    postPass->SetShaderSource(::MoveCubeShader);
    postPass->SetShaderEntryPoint("moveCube");
    postPass->AddRenderBuffer(postPositions);
    postPass->SetWorkgroups(1, 1, 1);
    wgpuRenderer->AddPostRenderComputePipeline(postPipeline);
    window->Render();
    postPipeline->ReleaseResources();
    const bool up = ++dispatches % 2 == 1;
    const double under = ::Probe(window, renderer, -0.9, up ? 1.2 : 0.0, 0.0);
    const double away = ::Probe(window, renderer, -0.9, up ? 0.0 : 1.2, 0.0, /*render=*/false);
    if (under > 0.25 * lit || std::abs(away - lit) > 3.0)
    {
      std::cerr << "After a post-render compute pipeline moved the cube and was released, the "
                << "plane is " << under << " under the cube and " << away << " where it left, for "
                << lit << " without shadows." << std::endl;
      success = false;
    }
  }

  success = ::CheckOcclusionCuller() && success;
  return success ? EXIT_SUCCESS : EXIT_FAILURE;
}
