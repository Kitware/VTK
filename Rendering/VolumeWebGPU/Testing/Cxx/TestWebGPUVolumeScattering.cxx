// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
// Volumetric scattering lights a sample by what reaches it through the volumes. A ball hangs over
// a slab, and the test asks whether the slab is dark where the ball stands between it and the
// light, and only there: for each kind of light, for what decides how far a shadow reaches, and
// after each change that moves the shadow or takes it away.

#include "vtkWebGPUVolumeTestHelpers.h"

#include "vtkCamera.h"
#include "vtkGPUVolumeRayCastMapper.h"
#include "vtkLight.h"
#include "vtkPlane.h"
#include "vtkRegressionTestImage.h"
#include "vtkRenderWindowInteractor.h"
#include "vtkRenderer.h"
#include "vtkVolume.h"
#include "vtkWebGPUVolumeRayCastCoordinator.h"
#include "vtkWebGPUVolumeRayCastMapper.h"

#include <string>
#include <vector>

namespace
{
using vtkWebGPUVolumeTest::ShadowScene;
const double* const Ball = ShadowScene::Ball;
const double* const Left = ShadowScene::Left;
const double* const Right = ShadowScene::Right;
}

int TestWebGPUVolumeScattering(int argc, char* argv[])
{
  ShadowScene scene;
  if (!vtkWebGPUVolumeTest::CheckClass(scene.Mapper, "vtkWebGPUVolumeRayCastMapper"))
  {
    return EXIT_FAILURE;
  }
  vtkGPUVolumeRayCastMapper* mapper = scene.Mapper;
  vtkVolumeProperty* property = scene.Volume->GetProperty();

  // The surface model knows nothing of what stands in the way of a light.
  mapper->SetVolumetricScatteringBlending(0.0);
  scene.Expect(scene.Brightness(Right) > 60.0, "the slab is drawn", scene.Brightness(Right));
  scene.ExpectNoShadow(Left, "without scattering");

  mapper->SetVolumetricScatteringBlending(2.0);
  scene.ExpectShadow(Left, "a light from the right");

  // The lights are followed through the volumes once, and not again for a frame in which nothing
  // they meet has changed: not for the same frame, and not for one seen from elsewhere.
  auto* coordinator = vtkWebGPUVolumeRayCastCoordinator::GetForRenderer(scene.Renderer);
  scene.Window->Render();
  const auto first = vtkWebGPUVolumeTest::Capture(scene.Window);
  const vtkTypeUInt64 followed = coordinator->GetNumberOfLightPasses();
  scene.Expect(followed > 0, "the lights are followed through the volumes", followed);
  scene.Window->Render();
  const auto again = vtkWebGPUVolumeTest::Capture(scene.Window);
  scene.Expect(vtkWebGPUVolumeTest::LargestDifference(first, again) == 0,
    "a frame drawn again is the same frame", vtkWebGPUVolumeTest::LargestDifference(first, again));
  vtkCamera* camera = scene.Renderer->GetActiveCamera();
  camera->SetPosition(31.5, 250.0, 100.0);
  camera->SetViewUp(0.0, 0.0, 1.0);
  scene.Renderer->ResetCameraClippingRange();
  scene.ExpectShadow(Left, "seen from elsewhere");
  camera->SetPosition(31.5, 250.0, 31.5);
  camera->SetViewUp(0.0, 0.0, 1.0);
  scene.Renderer->ResetCameraClippingRange();
  scene.Window->Render();
  scene.Expect(coordinator->GetNumberOfLightPasses() == followed,
    "moving the camera does not follow the lights again",
    coordinator->GetNumberOfLightPasses() - followed);

  // In between, the surface model has a say that grows with the gradient.
  const double shadowed = scene.Brightness(Left);
  mapper->SetVolumetricScatteringBlending(1.0);
  const double mixed = scene.Brightness(Left);
  mapper->SetVolumetricScatteringBlending(0.0);
  const double surface = scene.Brightness(Left);
  mapper->SetVolumetricScatteringBlending(2.0);
  scene.Expect(mixed >= shadowed - 1.0 && mixed <= surface + 1.0,
    "half the blending lies between the two models", mixed);

  // The shadow goes where the light sends it.
  const vtkTypeUInt64 before = coordinator->GetNumberOfLightPasses();
  scene.LightFrom(Left);
  scene.ExpectShadow(Right, "a light from the left");
  scene.Expect(coordinator->GetNumberOfLightPasses() == before + 1,
    "moving a light follows the lights again, once",
    coordinator->GetNumberOfLightPasses() - before);
  scene.LightFrom(Right);
  scene.ExpectShadow(Left, "a light from the right again");

  // What no longer stands in the way casts none: scalars that are let through, a clipped ball,
  // and a ball that is further off than the light is followed.
  scene.ClearBall();
  scene.ExpectNoShadow(Left, "a ball that is let through");
  scene.SolidBall();
  scene.ExpectShadow(Left, "a ball that is solid again");

  vtkNew<vtkPlane> below;
  below->SetOrigin(0.0, 22.0, 0.0);
  below->SetNormal(0.0, -1.0, 0.0);
  mapper->AddClippingPlane(below);
  scene.ExpectNoShadow(Left, "a ball that is clipped away");
  mapper->RemoveAllClippingPlanes();
  scene.ExpectShadow(Left, "a ball that is no longer clipped");

  // The march follows the last of the way to a sample itself, which is all of so short a reach.
  const vtkTypeUInt64 reaching = coordinator->GetNumberOfLightPasses();
  mapper->SetGlobalIlluminationReach(0.0);
  scene.ExpectNoShadow(Left, "a reach of one step");
  scene.Expect(coordinator->GetNumberOfLightPasses() == reaching,
    "a reach of one step needs no light pass", coordinator->GetNumberOfLightPasses() - reaching);
  mapper->SetGlobalIlluminationReach(1.0);
  scene.ExpectShadow(Left, "a reach of the whole way");

  // Only what is shaded is lit by the volumetric model, and only what is composited is in the way.
  property->ShadeOff();
  scene.ExpectNoShadow(Left, "an unshaded volume");
  property->ShadeOn();
  mapper->SetBlendModeToMaximumIntensity();
  scene.ExpectNoShadow(Left, "a maximum intensity projection");
  mapper->SetBlendModeToComposite();
  scene.ExpectShadow(Left, "a shaded composite again");

  // A light that is a point sends its rays out from where it is. The ball is on the way from this
  // one to Left as well.
  scene.Light->SetPositional(true);
  scene.Light->SetConeAngle(180.0);
  scene.Light->SetPosition(Ball[0] + 40.0, Ball[1] + 40.0, Ball[2]);
  scene.ExpectShadow(Left, "a point light");
  // And one in a cone lights what is in the cone, here a narrow one about the ball.
  scene.Light->SetConeAngle(25.0);
  scene.ExpectShadow(Left, "a spot light");
  scene.LightFrom(Right);

  // Four lights share a slab of the light volume. The one that casts the shadow asked about is
  // the sixth, in the second slab; the others shine down from over the ball and are faint.
  std::vector<vtkSmartPointer<vtkLight>> fill;
  scene.Renderer->RemoveAllLights();
  for (int i = 0; i < 5; ++i)
  {
    vtkNew<vtkLight> light;
    light->SetLightTypeToSceneLight();
    light->SetPosition(Ball[0], Ball[1] + 100.0, Ball[2]);
    light->SetFocalPoint(Ball[0], Ball[1], Ball[2]);
    light->SetIntensity(0.02);
    scene.Renderer->AddLight(light);
    fill.emplace_back(light);
  }
  scene.Renderer->AddLight(scene.Light);
  scene.ExpectShadow(Left, "the sixth of six lights");
  scene.LightFrom(Left);
  scene.ExpectShadow(Right, "the sixth of six lights, from the left");
  scene.LightFrom(Right);
  scene.Renderer->RemoveAllLights();

  // The light that comes with the camera puts every shadow behind what casts it.
  vtkNew<vtkLight> headlight;
  headlight->SetLightTypeToHeadlight();
  scene.Renderer->AddLight(headlight);
  scene.Expect(
    scene.Brightness(Right) > 60.0, "a headlight lights the slab", scene.Brightness(Right));
  scene.ExpectNoShadow(Left, "a headlight");
  // Its light gets to a sample the way the ray does. Followed all the way, what is left of it is
  // what is left of the ray, which takes no light pass, wherever the camera goes.
  const vtkTypeUInt64 headlit = coordinator->GetNumberOfLightPasses();
  camera->SetPosition(31.5, 250.0, 100.0);
  camera->SetViewUp(0.0, 0.0, 1.0);
  scene.Renderer->ResetCameraClippingRange();
  scene.ExpectNoShadow(Left, "a headlight, seen from elsewhere");
  const auto alongRay = vtkWebGPUVolumeTest::Capture(scene.Window);
  scene.Expect(coordinator->GetNumberOfLightPasses() == headlit,
    "a headlight that is followed all the way needs no light pass",
    coordinator->GetNumberOfLightPasses() - headlit);
  // A reach that stops short is followed through the light volume, from where the camera is. This
  // one stops short of nothing in the picture, so it draws the same picture.
  mapper->SetGlobalIlluminationReach(0.999);
  scene.Window->Render();
  const auto lightVolume = vtkWebGPUVolumeTest::Capture(scene.Window);
  scene.Expect(coordinator->GetNumberOfLightPasses() == headlit + 1,
    "a headlight that stops short is followed through the light volume",
    coordinator->GetNumberOfLightPasses() - headlit);
  scene.Expect(vtkWebGPUVolumeTest::MeanDifference(alongRay, lightVolume) < 2.0,
    "the light volume draws what following the ray does",
    vtkWebGPUVolumeTest::MeanDifference(alongRay, lightVolume));
  camera->SetPosition(31.5, 250.0, 31.5);
  camera->SetViewUp(0.0, 0.0, 1.0);
  scene.Renderer->ResetCameraClippingRange();
  scene.Window->Render();
  scene.Expect(coordinator->GetNumberOfLightPasses() == headlit + 2,
    "moving the camera follows its light through the light volume again, once",
    coordinator->GetNumberOfLightPasses() - headlit);
  mapper->SetGlobalIlluminationReach(1.0);
  scene.Renderer->RemoveAllLights();
  scene.Renderer->AddLight(scene.Light);

  // The camera is over the slab and so is the light, so what the slab sends to the camera it sends
  // back. Scattering forward leaves little of that and scattering backward more.
  const double evenly = scene.Brightness(Right);
  property->SetScatteringAnisotropy(0.8);
  const double forward = scene.Brightness(Right);
  property->SetScatteringAnisotropy(-0.8);
  const double backward = scene.Brightness(Right);
  property->SetScatteringAnisotropy(0.0);
  scene.Expect(forward < 0.7 * evenly, "scattering forward sends less back", forward / evenly);
  scene.Expect(backward > evenly, "scattering backward sends more back", backward / evenly);

  // Every volume that is composited stands in the way, also in the way of another. The ball is
  // a volume of its own here, and hiding it takes its shadow with it.
  mapper->SetInputData(vtkWebGPUVolumeTest::BallOverSlab(60, 0));
  vtkNew<vtkGPUVolumeRayCastMapper> ballMapper;
  ballMapper->SetInputData(vtkWebGPUVolumeTest::BallOverSlab(0, 255));
  ballMapper->UseJitteringOff();
  ballMapper->SetGlobalIlluminationReach(1.0);
  ballMapper->SetVolumetricScatteringBlending(2.0);
  vtkNew<vtkVolume> ball;
  ball->SetMapper(ballMapper);
  ball->SetProperty(property);
  scene.ExpectNoShadow(Left, "a slab on its own");
  scene.Renderer->AddVolume(ball);
  scene.ExpectShadow(Left, "a ball in a volume of its own");
  ball->VisibilityOff();
  scene.ExpectNoShadow(Left, "a hidden ball");
  ball->VisibilityOn();
  scene.ExpectShadow(Left, "a ball that is shown again");

  if (scene.Result != EXIT_SUCCESS)
  {
    return scene.Result;
  }
  const int result = vtkRegressionTestImage(scene.Window);
  if (result == vtkRegressionTester::DO_INTERACTOR)
  {
    scene.Interactor->Start();
  }
  return !result;
}
