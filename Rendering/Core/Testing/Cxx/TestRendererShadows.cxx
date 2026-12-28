// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
// Checks the shadows of vtkRenderer::SetUseShadows(): a cube above a plane shadows the plane where
// the light does not reach it and nowhere else, whatever the camera, and the information keys of
// the props and of the light, and the shadow attenuation of the light, change that as documented.

#include "vtkActor.h"
#include "vtkCamera.h"
#include "vtkCubeSource.h"
#include "vtkInformation.h"
#include "vtkLight.h"
#include "vtkNew.h"
#include "vtkPlaneSource.h"
#include "vtkPolyDataMapper.h"
#include "vtkProp.h"
#include "vtkProperty.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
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

bool Check(const std::string& name, double value, double expected, double tolerance)
{
  if (std::abs(value - expected) > tolerance)
  {
    std::cerr << name << ": got " << value << ", expected " << expected << " within " << tolerance
              << "." << std::endl;
    return false;
  }
  return true;
}
}

int TestRendererShadows(int, char*[])
{
  // A plane at z = 0 and a unit cube that floats from z = 0.5 to z = 1.5 above its center.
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

  // The light shines down and toward -x: the shadow of the cube on the plane covers x from
  // -1.25 to 0.25 and y from -0.5 to 0.5.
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

  // Looking straight down, the cube hides the plane from x = -0.5 to x = 0.5.
  vtkCamera* camera = renderer->GetActiveCamera();
  camera->ParallelProjectionOn();
  camera->SetPosition(0.0, 0.0, 10.0);
  camera->SetFocalPoint(0.0, 0.0, 0.0);
  camera->SetViewUp(0.0, 1.0, 0.0);
  camera->SetParallelScale(2.0);
  camera->SetClippingRange(1.0, 20.0);

  const double shadowed[3] = { -0.9, 0.0, 0.0 };
  const double besideShadow[3] = { -0.9, 1.0, 0.0 };
  const double beyondShadow[3] = { 1.5, 0.0, 0.0 };
  const double cubeTop[3] = { 0.0, 0.0, 1.5 };
  auto probe = [&](const double position[3])
  { return ::Probe(window, renderer, position[0], position[1], position[2]); };

  bool success = true;
  const double lit = probe(beyondShadow);
  const double litTop = probe(cubeTop);
  if (lit < 150.0)
  {
    std::cerr << "The light barely lights the plane: " << lit << "." << std::endl;
    success = false;
  }
  success &= ::Check("Without shadows", probe(shadowed), lit, 3.0);

  renderer->UseShadowsOn();
  if (probe(shadowed) > 0.25 * lit)
  {
    std::cerr << "The cube does not shadow the plane: " << probe(shadowed) << " of " << lit << "."
              << std::endl;
    success = false;
  }
  success &= ::Check("Beside the shadow", probe(besideShadow), lit, 3.0);
  success &= ::Check("Beyond the shadow", probe(beyondShadow), lit, 3.0);
  success &= ::Check("Top of the cube", probe(cubeTop), litTop, 3.0);

  // The shadow stays on the plane when the camera moves.
  camera->SetPosition(-6.0, 6.0, 8.0);
  camera->SetViewUp(0.0, 0.0, 1.0);
  renderer->ResetCameraClippingRange();
  if (probe(shadowed) > 0.25 * lit)
  {
    std::cerr << "The shadow left the plane with the camera: " << probe(shadowed) << " of " << lit
              << "." << std::endl;
    success = false;
  }
  success &= ::Check("Beside the shadow, camera moved", probe(besideShadow), lit, 3.0);
  success &= ::Check("Beyond the shadow, camera moved", probe(beyondShadow), lit, 3.0);
  camera->SetPosition(0.0, 0.0, 10.0);
  camera->SetFocalPoint(0.0, 0.0, 0.0);
  camera->SetViewUp(0.0, 1.0, 0.0);
  camera->SetClippingRange(1.0, 20.0);

  // A shadow removes the part of the light that the attenuation tells.
  light->SetShadowAttenuation(0.5f);
  success &= ::Check("Half attenuated shadow", probe(shadowed), 0.5 * lit, 0.1 * lit);
  light->SetShadowAttenuation(1.0f);

  // The shadow follows the cube.
  cube->SetPosition(0.0, 1.5, 0.0);
  success &= ::Check("Where the cube was", probe(shadowed), lit, 3.0);
  if (::Probe(window, renderer, -0.9, 1.5, 0.0) > 0.25 * lit)
  {
    std::cerr << "The shadow did not follow the cube." << std::endl;
    success = false;
  }
  cube->SetPosition(0.0, 0.0, 0.0);

  // A light can be told not to cast shadows.
  vtkNew<vtkInformation> lightKeys;
  lightKeys->Set(vtkLight::CAST_SHADOWS(), 0);
  light->SetInformation(lightKeys);
  success &= ::Check("Light that casts no shadows", probe(shadowed), lit, 3.0);
  light->SetInformation(nullptr);
  if (probe(shadowed) > 0.25 * lit)
  {
    std::cerr << "The light does not cast shadows again." << std::endl;
    success = false;
  }

  // A prop can be told not to cast shadows.
  vtkNew<vtkInformation> cubeKeys;
  cubeKeys->Set(vtkProp::SHADOW_OCCLUDER(), 0);
  cube->SetPropertyKeys(cubeKeys);
  success &= ::Check("Cube that casts no shadows", probe(shadowed), lit, 3.0);
  cube->SetPropertyKeys(nullptr);

  // A prop can be told not to receive shadows.
  vtkNew<vtkInformation> groundKeys;
  groundKeys->Set(vtkProp::SHADOW_RECEIVER(), 0);
  ground->SetPropertyKeys(groundKeys);
  success &= ::Check("Plane that receives no shadows", probe(shadowed), lit, 3.0);
  ground->SetPropertyKeys(nullptr);
  if (probe(shadowed) > 0.25 * lit)
  {
    std::cerr << "The plane does not receive shadows again." << std::endl;
    success = false;
  }

  // A spot light above the cube and toward +x: the shadow of the cube on the plane covers x from
  // -1.33 to 0.36.
  light->SetPositional(true);
  light->SetPosition(2.0, 0.0, 6.0);
  light->SetFocalPoint(0.0, 0.0, 0.0);
  light->SetConeAngle(30.0);
  renderer->UseShadowsOff();
  const double spotLit = probe(shadowed);
  const double spotLitBeyond = probe(beyondShadow);
  renderer->UseShadowsOn();
  if (probe(shadowed) > 0.25 * spotLit)
  {
    std::cerr << "The cube does not shadow the plane under a spot light: " << probe(shadowed)
              << " of " << spotLit << "." << std::endl;
    success = false;
  }
  success &=
    ::Check("Beyond the shadow of the spot light", probe(beyondShadow), spotLitBeyond, 3.0);

  // A light that shines all around casts no shadows.
  light->SetConeAngle(120.0);
  renderer->UseShadowsOff();
  const double pointLit = probe(shadowed);
  renderer->UseShadowsOn();
  success &= ::Check("Point light", probe(shadowed), pointLit, 3.0);

  return success ? EXIT_SUCCESS : EXIT_FAILURE;
}
