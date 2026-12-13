// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
// Checks the shadow maps of the WebGPU renderer where they meet the rest of the backend: physically
// based shading, occluders that the camera does not see, render bundles, the resolution of the
// maps, several lights, a render pass, hardware selection and a resized window.

#include "vtkActor.h"
#include "vtkCamera.h"
#include "vtkCameraPass.h"
#include "vtkCompositeDataDisplayAttributes.h"
#include "vtkCompositePolyDataMapper.h"
#include "vtkCubeSource.h"
#include "vtkGlyph3DMapper.h"
#include "vtkHardwareSelector.h"
#include "vtkInformation.h"
#include "vtkLight.h"
#include "vtkLightsPass.h"
#include "vtkMultiBlockDataSet.h"
#include "vtkNew.h"
#include "vtkOpaquePass.h"
#include "vtkPlane.h"
#include "vtkPlaneSource.h"
#include "vtkPoints.h"
#include "vtkPolyData.h"
#include "vtkPolyDataMapper.h"
#include "vtkProperty.h"
#include "vtkRenderPassCollection.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkSelection.h"
#include "vtkSequencePass.h"
#include "vtkShadowMapBakerPass.h"
#include "vtkShadowMapPass.h"
#include "vtkSmartPointer.h"
#include "vtkToneMappingPass.h"
#include "vtkUnsignedCharArray.h"
#include "vtkWebGPURenderer.h"

#include <cmath>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

namespace
{
// Mean of the color channels, from 0 to 255, of the pixel that shows a position of the scene.
double Probe(vtkRenderWindow* window, vtkRenderer* renderer, double x, double y, double z)
{
  window->Render();
  renderer->SetWorldPoint(x, y, z, 1.0);
  renderer->WorldToDisplay();
  const double* display = renderer->GetDisplayPoint();
  const int column = static_cast<int>(std::lround(display[0]));
  const int row = static_cast<int>(std::lround(display[1]));
  vtkNew<vtkUnsignedCharArray> pixel;
  window->GetRGBACharPixelData(column, row, column, row, 0, pixel);
  return (pixel->GetValue(0) + pixel->GetValue(1) + pixel->GetValue(2)) / 3.0;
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

  const double lit = unshadowed();
  renderer->UseShadowsOn();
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
  light->Modified();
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

  return success ? EXIT_SUCCESS : EXIT_FAILURE;
}
