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

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

namespace
{
using vtkWebGPUVolumeTest::ShadowScene;
const double* const Ball = ShadowScene::Ball;
const double* const Left = ShadowScene::Left;
const double* const Right = ShadowScene::Right;
}

/// A volume of 64 voxels each way that holds \a value in the given block of them and nothing
/// anywhere else.
vtkSmartPointer<vtkImageData> Block(const int low[3], const int high[3], unsigned char value)
{
  vtkSmartPointer<vtkImageData> image = vtkSmartPointer<vtkImageData>::New();
  image->SetDimensions(64, 64, 64);
  image->AllocateScalars(VTK_UNSIGNED_CHAR, 1);
  auto* scalars = vtkUnsignedCharArray::SafeDownCast(image->GetPointData()->GetScalars());
  vtkIdType index = 0;
  for (int z = 0; z < 64; ++z)
  {
    for (int y = 0; y < 64; ++y)
    {
      for (int x = 0; x < 64; ++x, ++index)
      {
        const bool inside =
          x >= low[0] && x <= high[0] && y >= low[1] && y <= high[1] && z >= low[2] && z <= high[2];
        scalars->SetValue(index, inside ? value : 0);
      }
    }
  }
  return image;
}

/// A light in among the volumes: a plate that is seen from above, a point light, and a block of
/// something black and dense that is put where it should or should not shadow the plate.
int TestLightAmongVolumes()
{
  ShadowScene scene;
  const int plateLow[3] = { 2, 12, 2 };
  const int plateHigh[3] = { 61, 14, 61 };
  scene.Mapper->SetInputData(Block(plateLow, plateHigh, 60));
  scene.Mapper->SetVolumetricScatteringBlending(2.0);
  // Nothing of the background shows through, so that what is behind the plate changes nothing
  // of what is drawn of it.
  scene.Renderer->SetBackground(0.0, 0.0, 0.0);
  scene.Light->SetPositional(true);
  scene.Light->SetConeAngle(180.0);

  vtkNew<vtkColorTransferFunction> black;
  black->AddRGBPoint(0.0, 0.0, 0.0, 0.0);
  black->AddRGBPoint(255.0, 0.0, 0.0, 0.0);
  vtkNew<vtkPiecewiseFunction> dense;
  dense->AddPoint(0.0, 0.0);
  dense->AddPoint(100.0, 0.0);
  dense->AddPoint(200.0, 0.9);
  dense->AddPoint(255.0, 0.9);
  vtkNew<vtkVolumeProperty> property;
  property->SetColor(black);
  property->SetScalarOpacity(dense);
  property->SetScalarOpacityUnitDistance(1.0);
  property->SetInterpolationTypeToLinear();
  property->ShadeOff();
  vtkNew<vtkGPUVolumeRayCastMapper> blockMapper;
  blockMapper->UseJitteringOff();
  vtkNew<vtkVolume> block;
  block->SetMapper(blockMapper);
  block->SetProperty(property);
  scene.Renderer->AddVolume(block);

  // The light is under the plate and the block is under the light. The light that reaches the
  // plate has not been through the block, however close to the plate the light is: what is
  // followed towards a light ends at the light. The samples are two apart here, so that what the
  // march follows of the way to a sample would go on through the light.
  const int underLow[3] = { 2, 2, 2 };
  const int underHigh[3] = { 61, 8, 61 };
  blockMapper->SetInputData(Block(underLow, underHigh, 255));
  for (vtkGPUVolumeRayCastMapper* mapper : { scene.Mapper.Get(), blockMapper.Get() })
  {
    mapper->AutoAdjustSampleDistancesOff();
    mapper->SetSampleDistance(2.0);
  }
  scene.Light->SetPosition(32.0, 10.5, 32.0);
  scene.Light->SetFocalPoint(32.0, 14.0, 32.0);
  const double middle[3] = { 32.0, 14.0, 32.0 };
  const double over = scene.Brightness(middle);
  block->VisibilityOff();
  const double alone = scene.Brightness(middle);
  block->VisibilityOn();
  scene.Expect(alone > 20.0, "a light under the plate lights it", alone);
  scene.Expect(over > 0.9 * alone && over < 1.1 * alone,
    "what is on the other side of a light does not shadow", over / alone);
  for (vtkGPUVolumeRayCastMapper* mapper : { scene.Mapper.Get(), blockMapper.Get() })
  {
    mapper->AutoAdjustSampleDistancesOn();
  }

  // The light is over the plate and under the middle of the volumes, which is the way its light
  // volume looks: up, and not at the plate. A block between the light and the plate shadows the
  // plate all the same, where the light that goes by the block does not reach.
  const int betweenLow[3] = { 36, 20, 24 };
  const int betweenHigh[3] = { 44, 22, 40 };
  blockMapper->SetInputData(Block(betweenLow, betweenHigh, 255));
  scene.Light->SetPosition(32.0, 28.0, 32.0);
  scene.Light->SetFocalPoint(32.0, 14.0, 32.0);
  const double shadowed[3] = { 48.0, 14.0, 32.0 };
  const double clear[3] = { 16.0, 14.0, 32.0 };
  scene.Window->Render();
  const auto frame = vtkWebGPUVolumeTest::Capture(scene.Window);
  const double dark = vtkWebGPUVolumeTest::BrightnessAt(frame, scene.Renderer, shadowed);
  const double bright = vtkWebGPUVolumeTest::BrightnessAt(frame, scene.Renderer, clear);
  scene.Expect(bright > 20.0, "a light over the plate lights it", bright);
  scene.Expect(dark < ShadowScene::Dark * bright,
    "a block shadows the plate where the light volume does not look", dark / bright);
  return scene.Result;
}

/// A block that fills its volume, so that the light meets it where its light volume begins.
/// Nothing stands between the light and that face, which is then as bright when the light is
/// followed all the way as when it is followed for one step.
int TestLitFace()
{
  ShadowScene scene;
  const int low[3] = { 0, 0, 0 };
  const int high[3] = { 63, 63, 63 };
  scene.Mapper->SetInputData(Block(low, high, 60));
  scene.Mapper->SetVolumetricScatteringBlending(2.0);
  // Dense, so that what is seen is the face and little of what is under it, which a light that
  // is followed further does leave darker.
  scene.Opacity->RemoveAllPoints();
  scene.Opacity->AddPoint(0.0, 0.0);
  scene.Opacity->AddPoint(20.0, 0.0);
  scene.Opacity->AddPoint(50.0, 0.9);
  scene.Opacity->AddPoint(255.0, 0.9);
  // Straight down on the face that the camera looks at.
  scene.Light->SetPosition(31.5, 163.0, 31.5);
  scene.Light->SetFocalPoint(31.5, 63.0, 31.5);
  scene.Renderer->ResetCameraClippingRange();

  const double face[3] = { 31.5, 63.0, 31.5 };
  scene.Mapper->SetGlobalIlluminationReach(0.0);
  const double oneStep = scene.Brightness(face);
  scene.Mapper->SetGlobalIlluminationReach(1.0);
  const double allTheWay = scene.Brightness(face);
  scene.Expect(oneStep > 20.0, "a face that the light comes straight down on is lit", oneStep);
  scene.Expect(std::abs(allTheWay / oneStep - 1.0) < 0.1,
    "a face where the light volume begins is not behind any of it", allTheWay / oneStep);
  return scene.Result;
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

  // What the camera does not see casts its shadow all the same, and turning the camera away from
  // it follows no light again. The bricks of the ball are out of sight here.
  const double inSightShare = scene.Share(Left);
  const vtkTypeUInt64 inSight = coordinator->GetNumberOfLightPasses();
  camera->SetFocalPoint(Left[0], Left[1], Left[2]);
  camera->SetPosition(Left[0], 250.0, Left[2]);
  camera->SetViewAngle(2.0);
  scene.Renderer->ResetCameraClippingRange();
  const double underBall = scene.Brightness(Left);
  scene.Expect(coordinator->GetNumberOfLightPasses() == inSight,
    "looking away from the ball does not follow the lights again",
    coordinator->GetNumberOfLightPasses() - inSight);
  ball->VisibilityOff();
  const double underNothing = scene.Brightness(Left);
  ball->VisibilityOn();
  scene.Expect(underBall / underNothing < inSightShare + 0.1,
    "a ball that is out of sight shadows the slab as much as one in sight",
    underBall / underNothing);
  camera->SetFocalPoint(31.5, 11.0, 31.5);
  camera->SetPosition(31.5, 250.0, 31.5);
  camera->SetViewAngle(30.0);
  scene.Renderer->ResetCameraClippingRange();

  // The model and how far it reaches are each mapper's own to ask for, whichever of them the
  // renderer comes to first. A volume casts a shadow whether or not it asks for the model.
  const auto unequal = [&](const std::string& order)
  {
    ballMapper->SetVolumetricScatteringBlending(0.0);
    scene.ExpectShadow(Left, order + ", a ball that does not scatter over a slab that does");
    mapper->SetVolumetricScatteringBlending(0.0);
    ballMapper->SetVolumetricScatteringBlending(2.0);
    scene.ExpectNoShadow(Left, order + ", a ball that scatters over a slab that does not");
    mapper->SetVolumetricScatteringBlending(2.0);
    mapper->SetGlobalIlluminationReach(0.0);
    scene.ExpectNoShadow(
      Left, order + ", a slab that reaches one step under a ball that reaches far");
    mapper->SetGlobalIlluminationReach(1.0);
    ballMapper->SetGlobalIlluminationReach(0.0);
    scene.ExpectShadow(
      Left, order + ", a slab that reaches far under a ball that reaches one step");
    ballMapper->SetGlobalIlluminationReach(1.0);
  };
  unequal("the slab first");
  scene.Renderer->RemoveVolume(scene.Volume);
  scene.Renderer->AddVolume(scene.Volume);
  unequal("the ball first");

  // What a volume makes of the light that reaches it casts no shadow, so it does not follow the
  // lights again. What it lets through does.
  scene.Window->Render();
  const vtkTypeUInt64 cast = coordinator->GetNumberOfLightPasses();
  property->SetScatteringAnisotropy(0.5);
  scene.Window->Render();
  property->SetDiffuse(0.8);
  scene.Window->Render();
  property->GetRGBTransferFunction()->AddRGBPoint(128.0, 0.8, 0.8, 0.8);
  scene.Window->Render();
  scene.Expect(coordinator->GetNumberOfLightPasses() == cast,
    "how a volume scatters and what color it is do not follow the lights again",
    coordinator->GetNumberOfLightPasses() - cast);
  scene.Opacity->AddPoint(255.0, 0.35);
  scene.Window->Render();
  scene.Expect(coordinator->GetNumberOfLightPasses() == cast + 1,
    "what a volume lets through follows the lights again, once",
    coordinator->GetNumberOfLightPasses() - cast);
  scene.SolidBall();
  property->SetScatteringAnisotropy(0.0);
  property->SetDiffuse(1.0);

  // A ray starts at the near plane and the light of the camera at the camera. With the ball
  // nearer than that plane the ray has not been through what the light has, so the light is
  // followed through the light volume, and the ball that is not drawn shadows the slab under it
  // as it does for a reach that stops just short.
  scene.Renderer->RemoveAllLights();
  vtkNew<vtkLight> ownLight;
  ownLight->SetLightTypeToHeadlight();
  scene.Renderer->AddLight(ownLight);
  camera->SetClippingRange(230.0, 300.0);
  const double under[3] = { 32.0, 14.0, 32.0 };
  const auto shareUnder = [&]()
  {
    scene.Window->Render();
    const auto frame = vtkWebGPUVolumeTest::Capture(scene.Window);
    return vtkWebGPUVolumeTest::BrightnessAt(frame, scene.Renderer, under) /
      std::max(vtkWebGPUVolumeTest::BrightnessAt(frame, scene.Renderer, Right), 1.0);
  };
  const vtkTypeUInt64 clipped = coordinator->GetNumberOfLightPasses();
  const double allTheWay = shareUnder();
  scene.Expect(coordinator->GetNumberOfLightPasses() == clipped + 1,
    "a headlight whose light starts nearer than the rays do is followed through the light volume",
    coordinator->GetNumberOfLightPasses() - clipped);
  mapper->SetGlobalIlluminationReach(0.999);
  ballMapper->SetGlobalIlluminationReach(0.999);
  const double justShort = shareUnder();
  mapper->SetGlobalIlluminationReach(1.0);
  ballMapper->SetGlobalIlluminationReach(1.0);
  scene.Expect(
    allTheWay < ShadowScene::Dark, "a ball nearer than the near plane shadows the slab", allTheWay);
  scene.Expect(std::abs(allTheWay - justShort) < 0.1,
    "and as much as it does for a reach that stops just short", allTheWay - justShort);
  scene.Renderer->ResetCameraClippingRange();

  // The rays of a parallel projection all go one way, so how far off the camera is changes
  // nothing of the angle that light is turned through to follow them.
  camera->ParallelProjectionOn();
  camera->SetParallelScale(40.0);
  property->SetScatteringAnisotropy(-0.7);
  const double farOff = scene.Brightness(Right);
  camera->SetPosition(31.5, 80.0, 31.5);
  scene.Renderer->ResetCameraClippingRange();
  const double nearBy = scene.Brightness(Right);
  scene.Expect(farOff > 20.0 && std::abs(nearBy / farOff - 1.0) < 0.05,
    "a parallel projection scatters the same from any distance", nearBy / farOff);
  camera->ParallelProjectionOff();
  camera->SetPosition(31.5, 250.0, 31.5);
  scene.Renderer->ResetCameraClippingRange();
  property->SetScatteringAnisotropy(0.0);
  scene.Renderer->RemoveAllLights();
  scene.Renderer->AddLight(scene.Light);

  if (TestLightAmongVolumes() != EXIT_SUCCESS || TestLitFace() != EXIT_SUCCESS)
  {
    scene.Result = EXIT_FAILURE;
  }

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
