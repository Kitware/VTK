// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
// Checks the shadows of a render pass chain built with vtkShadowMapBakerPass and
// vtkShadowMapPass, which every rendering backend implements: a cube above a plane shadows the
// plane, with any resolution of the baker, and the keys of the passes keep the plane and the cube
// out of the shadows as documented.

#include "vtkActor.h"
#include "vtkCamera.h"
#include "vtkCameraPass.h"
#include "vtkCubeSource.h"
#include "vtkInformation.h"
#include "vtkInformationIntegerKey.h"
#include "vtkInformationKeyLookup.h"
#include "vtkLight.h"
#include "vtkNew.h"
#include "vtkObjectFactory.h"
#include "vtkPlaneSource.h"
#include "vtkPolyDataMapper.h"
#include "vtkProp.h"
#include "vtkProperty.h"
#include "vtkRenderPassCollection.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkSequencePass.h"
#include "vtkShadowMapBakerPass.h"
#include "vtkShadowMapPass.h"
#include "vtkUnsignedCharArray.h"

#include <cmath>
#include <cstdlib>
#include <iostream>
#include <string>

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

int TestShadowMapPassChain(int, char*[])
{
  // A plane at z = 0 and a unit cube that floats from z = 0.5 to z = 1.5 above its center. The
  // light shines down and toward -x: the cube shadows the plane from x = -1.25 to x = 0.25.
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

  auto shadowed = [&]() { return ::Probe(window, renderer, -0.9, 0.0, 0.0); };
  auto unshadowed = [&]() { return ::Probe(window, renderer, 1.5, 0.0, 0.0); };
  const double lit = unshadowed();
  bool success = true;
  if (std::abs(shadowed() - lit) > 3.0)
  {
    std::cerr << "The plane is not evenly lit without shadows." << std::endl;
    success = false;
  }

  // The passes that applications build, as in the OpenGL examples.
  vtkNew<vtkShadowMapPass> shadows;
  vtkNew<vtkRenderPassCollection> passes;
  passes->AddItem(shadows->GetShadowMapBakerPass());
  passes->AddItem(shadows);
  vtkNew<vtkSequencePass> sequence;
  sequence->SetPasses(passes);
  vtkNew<vtkCameraPass> cameraPass;
  cameraPass->SetDelegatePass(sequence);
  renderer->SetPass(cameraPass);

  // The OpenGL backend filters exponential shadow maps, which let some light through.
  auto check = [&](const std::string& name)
  {
    const double inShadow = shadowed();
    const double outside = unshadowed();
    if (inShadow > 0.5 * lit || std::abs(outside - lit) > 3.0)
    {
      std::cerr << name << ": " << inShadow << " in the shadow and " << outside
                << " outside of it, for " << lit << " without shadows." << std::endl;
      success = false;
    }
  };
  check("Shadow map passes");
  if (!shadows->GetShadowMapBakerPass()->GetHasShadows())
  {
    std::cerr << "The baker reports no shadows." << std::endl;
    success = false;
  }

  shadows->GetShadowMapBakerPass()->SetResolution(256);
  check("Shadow map passes, 256 texels");
  shadows->GetShadowMapBakerPass()->SetResolution(1024);

  // The keys of the passes are the keys of the props and the light, with the names and the
  // locations that a serialized state finds them by.
  struct NamedKey
  {
    vtkInformationKey* PassKey;
    vtkInformationKey* Key;
    const char* Name;
    const char* Location;
  };
  for (const NamedKey& key : { NamedKey{ vtkShadowMapBakerPass::OCCLUDER(),
                                 vtkProp::SHADOW_OCCLUDER(), "OCCLUDER", "vtkShadowMapBakerPass" },
         NamedKey{ vtkShadowMapPass::RECEIVER(), vtkProp::SHADOW_RECEIVER(), "RECEIVER",
           "vtkShadowMapPass" },
         NamedKey{ vtkShadowMapBakerPass::CAST_SHADOWS(), vtkLight::CAST_SHADOWS(), "CAST_SHADOWS",
           "vtkShadowMapBakerPass" } })
  {
    if (key.PassKey != key.Key || vtkInformationKeyLookup::Find(key.Name, key.Location) != key.Key)
    {
      std::cerr << "The key " << key.Location << "::" << key.Name
                << " is not the key of the props or the light that has its name." << std::endl;
      success = false;
    }
  }

  // The keys of the passes are the keys of RenderingCore.
  vtkNew<vtkInformation> groundKeys;
  groundKeys->Set(vtkShadowMapPass::RECEIVER(), 0);
  ground->SetPropertyKeys(groundKeys);
  // The OpenGL mappers rebuild their shaders when the property of the actor changes, not when its
  // keys do.
  ground->GetProperty()->Modified();
  if (std::abs(shadowed() - lit) > 3.0)
  {
    std::cerr << "A plane that receives no shadows is shadowed." << std::endl;
    success = false;
  }
  ground->SetPropertyKeys(nullptr);
  ground->GetProperty()->Modified();
  vtkNew<vtkInformation> cubeKeys;
  cubeKeys->Set(vtkShadowMapBakerPass::OCCLUDER(), 0);
  cube->SetPropertyKeys(cubeKeys);
  if (std::abs(shadowed() - lit) > 3.0)
  {
    std::cerr << "A cube that casts no shadows shadows the plane." << std::endl;
    success = false;
  }
  cube->SetPropertyKeys(nullptr);
  vtkNew<vtkInformation> lightKeys;
  lightKeys->Set(vtkShadowMapBakerPass::CAST_SHADOWS(), 0);
  light->SetInformation(lightKeys);
  if (std::abs(shadowed() - lit) > 3.0)
  {
    std::cerr << "A light that casts no shadows is shadowed." << std::endl;
    success = false;
  }
  light->SetInformation(nullptr);
  check("Shadow map passes again");

  // Without the passes, no shadows.
  renderer->SetPass(nullptr);
  if (std::abs(shadowed() - lit) > 3.0)
  {
    std::cerr << "The shadows remain without the passes." << std::endl;
    success = false;
  }
  shadows->ReleaseGraphicsResources(window);

  // With both backends loaded, the object factory may prefer the other one after the renderer was
  // created. The shadows of the renderer and the passes it creates itself must not mix them.
  const std::string preferences = vtkObjectFactory::GetPreferences();
  const bool openGL = std::string(renderer->GetClassName()).find("OpenGL") != std::string::npos;
  vtkObjectFactory::SetPreferences(openGL ? "RenderingBackend=WebGPU" : "RenderingBackend=OpenGL");
  renderer->UseShadowsOn();
  if (shadowed() > 0.5 * lit || std::abs(unshadowed() - lit) > 3.0)
  {
    std::cerr << "UseShadows with the other backend preferred: " << shadowed() << " in the shadow."
              << std::endl;
    success = false;
  }
  renderer->UseShadowsOff();
  vtkObjectFactory::SetPreferences(preferences);
  renderer->ReleaseGraphicsResources(window);
  return success ? EXIT_SUCCESS : EXIT_FAILURE;
}
