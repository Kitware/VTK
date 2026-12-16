// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
// The volumetric model follows a light through the samples that the ray caster would draw, so the
// types a shader property selects shape the shadows as they shape the picture: what clip()
// rejects and what opacity() lets through casts none, scatter() has a say in how much of a light
// gets to a sample and how much of it the sample turns towards the eye, and lit() has the last
// word on a sample that the model has lit.

#include "vtkWebGPUVolumeTestHelpers.h"

#include "vtkCommand.h"
#include "vtkPiecewiseFunction.h"
#include "vtkTestErrorObserver.h"
#include "vtkVolumeProperty.h"

#include "vtkSlangShaderManager.h"
#include "vtkTesting.h"
#include "vtkUniforms.h"
#include "vtkWebGPUShaderProperty.h"
#include "vtkWebGPUVolumeRayCastCoordinator.h"

#include <cstdlib>
#include <iostream>

namespace
{
using vtkWebGPUVolumeTest::ShadowScene;
const double* const Left = ShadowScene::Left;
const double* const Right = ShadowScene::Right;

const char* const Hooks = R"(
module test_volume_shadow_hooks;
import slangkit_volume;

public struct Shadows : IVolumeShaderHooks
{
    float ceiling;
    float thin;
    int   mark;
    int   flat;
    int   scattering;
    float turn;

    public override bool clip(VolumeSample s)
    {
        return s.position.y < ceiling;
    }
    public override void opacity(inout VolumeSample s)
    {
        if (s.normalized > 0.3f)
            s.opacity *= thin;
        // The march hands this a sample whose gradient it has not filled in yet.
        if (flat == 1 && s.normalized > 0.3f && length(s.gradient) == 0.f)
            s.opacity = 0.f;
    }
    public override void scatter(inout VolumeScatter s)
    {
        // Nothing stands in the way of the light.
        if (scattering == 1)
            s.transmittance = 1.f;
        // The sample turns none of the light towards the eye.
        if (scattering == 2)
            s.phase = 0.f;
        // It turns only the light that comes straight from the first light, and that only when
        // the cosine of the angle it turns it by is the one asked for.
        if (scattering == 3 && (s.lightIndex != 0u || s.order != 0u || abs(s.cosine - turn) > 0.1f))
            s.phase = 0.f;
    }
    public override void lit(inout VolumeSample s)
    {
        if (mark == 1)
            s.color = float3(0.f, 1.f, 0.f);
    }
};
)";

/// Types that do what only a fragment stage can: a light pass cannot be made of them.
const char* const FragmentOnly = R"(
module test_volume_fragment_only_hooks;
import slangkit_volume;

public struct FragmentOnly : IVolumeShaderHooks
{
    public override void opacity(inout VolumeSample s)
    {
        if (s.normalized > 2.f)
            discard;
    }
    public override void lit(inout VolumeSample s)
    {
        s.color = float3(0.f, 1.f, 0.f);
    }
};
)";

/// Whether the pixel that the given place is drawn at is green and little else.
bool Green(ShadowScene& scene, const double place[3])
{
  scene.Window->Render();
  const auto frame = vtkWebGPUVolumeTest::Capture(scene.Window);
  scene.Renderer->SetWorldPoint(place[0], place[1], place[2], 1.0);
  scene.Renderer->WorldToDisplay();
  const double* display = scene.Renderer->GetDisplayPoint();
  const unsigned char* pixel =
    frame.At(static_cast<int>(display[0] + 0.5), static_cast<int>(display[1] + 0.5));
  return pixel[1] > 150 && pixel[0] < 40 && pixel[2] < 40;
}
}

int TestSlangVolumeScattering(int, char*[])
{
  if (!vtkSlangShaderManager::IsSlangAvailable())
  {
    std::cout << "Slang is unavailable; skipping.\n";
    return VTK_SKIP_RETURN_CODE;
  }

  ShadowScene scene;
  auto* shader = vtkWebGPUShaderProperty::SafeDownCast(scene.Volume->GetShaderProperty());
  if (!vtkWebGPUVolumeTest::CheckClass(scene.Mapper, "vtkWebGPUVolumeRayCastMapper") ||
    shader == nullptr)
  {
    std::cerr << "This test needs the WebGPU volume mapper and shader property.\n";
    return EXIT_FAILURE;
  }
  scene.Mapper->SetVolumetricScatteringBlending(2.0);

  // The Slang ray caster draws the shadow that the WGSL one does.
  scene.Window->Render();
  const auto wgsl = vtkWebGPUVolumeTest::Capture(scene.Window);
  shader->UseSlangOn();
  scene.ExpectShadow(Left, "the default types");
  const auto plain = vtkWebGPUVolumeTest::Capture(scene.Window);
  scene.Expect(vtkWebGPUVolumeTest::MeanDifference(wgsl, plain) < 1.0,
    "the Slang ray caster draws what the WGSL one does",
    vtkWebGPUVolumeTest::MeanDifference(wgsl, plain));

  // The default types make nothing of the camera, so the lights are not followed again for a
  // frame in which nothing they meet has changed.
  auto* coordinator = vtkWebGPUVolumeRayCastCoordinator::GetForRenderer(scene.Renderer);
  vtkTypeUInt64 followed = coordinator->GetNumberOfLightPasses();
  scene.Window->Render();
  scene.Expect(coordinator->GetNumberOfLightPasses() == followed,
    "the default types do not follow the lights again for the same frame",
    coordinator->GetNumberOfLightPasses() - followed);

  // Types that leave every sample as it is leave the shadow as it is.
  shader->SetSlangModule(Hooks);
  shader->SetSlangSpecialization("IVolumeShaderHooks", "Shadows");
  vtkUniforms* values = shader->GetFragmentCustomUniforms();
  values->SetUniformf("hooks.ceiling", 1.0e9f);
  values->SetUniformf("hooks.thin", 1.0f);
  values->SetUniformi("hooks.mark", 0);
  values->SetUniformi("hooks.flat", 0);
  values->SetUniformi("hooks.scattering", 0);
  values->SetUniformf("hooks.turn", 0.0f);
  scene.ExpectShadow(Left, "types that change nothing");
  const auto hooked = vtkWebGPUVolumeTest::Capture(scene.Window);
  scene.Expect(vtkWebGPUVolumeTest::MeanDifference(plain, hooked) < 1.0,
    "types that change nothing draw what the default types do",
    vtkWebGPUVolumeTest::MeanDifference(plain, hooked));

  // Selected types may make a shadow of anything they are handed, so the lights are followed
  // again for every frame they draw.
  followed = coordinator->GetNumberOfLightPasses();
  scene.Window->Render();
  scene.Expect(coordinator->GetNumberOfLightPasses() == followed + 1,
    "selected types follow the lights again for every frame",
    coordinator->GetNumberOfLightPasses() - followed);

  // clip() rejects the samples above the slab, the ball among them. Nothing but the value of a
  // field changes here and when the ball comes back.
  values->SetUniformf("hooks.ceiling", 22.0f);
  scene.ExpectNoShadow(Left, "a ball that clip() rejects");
  values->SetUniformf("hooks.ceiling", 1.0e9f);
  scene.ExpectShadow(Left, "a ball that clip() keeps again");

  // opacity() lets the scalars of the ball through, which it tells from those of the slab by the
  // normalized scalar it is handed.
  values->SetUniformf("hooks.thin", 0.0f);
  scene.ExpectNoShadow(Left, "a ball that opacity() lets through");
  values->SetUniformf("hooks.thin", 1.0f);
  scene.ExpectShadow(Left, "a ball that opacity() leaves alone again");

  // opacity() is handed the same sample where a light goes as where a ray does: one whose
  // gradient is not filled in yet, whether or not the volume has a use for the gradient. So what
  // it makes of that gradient hides the ball from the light as it hides it from the camera.
  vtkNew<vtkPiecewiseFunction> gradientOpacity;
  gradientOpacity->AddPoint(0.0, 1.0);
  gradientOpacity->AddPoint(255.0, 1.0);
  scene.Volume->GetProperty()->SetGradientOpacity(gradientOpacity);
  scene.Volume->GetProperty()->DisableGradientOpacityOff();
  values->SetUniformi("hooks.flat", 1);
  scene.ExpectNoShadow(Left, "a ball that opacity() hides by a gradient it is not handed");
  values->SetUniformi("hooks.flat", 0);
  scene.Volume->GetProperty()->DisableGradientOpacityOn();
  scene.ExpectShadow(Left, "a ball that opacity() shows again");

  // scatter() is handed how much of the light gets to a sample, so it lights what the ball
  // shadows.
  const double lit = scene.Brightness(Right);
  values->SetUniformi("hooks.scattering", 1);
  scene.ExpectNoShadow(Left, "a shadow that scatter() lets the light into");

  // It is handed how much of that light the sample turns towards the eye as well. Nothing else
  // lights the slab, which has no ambient light and is drawn by the volumetric model alone.
  values->SetUniformi("hooks.scattering", 2);
  double left = scene.Brightness(Right) / lit;
  scene.Expect(left < 0.1, "scatter() keeps the light from the eye", left);

  // The light comes down at half a right angle and the eye is overhead, so the light turns back
  // by three halves of a right angle to get there: the cosine is that of the angle between the
  // way the light goes and the way to the eye. The first of the four octaves is the light that
  // comes straight from the light. A slab that scatters evenly has 8/15 of its light from it at
  // the top and less below, where the other octaves have lost less on the way.
  values->SetUniformi("hooks.scattering", 3);
  values->SetUniformf("hooks.turn", -0.7071f);
  left = scene.Brightness(Right) / lit;
  scene.Expect(left > 0.3 && left < 0.6, "scatter() is handed the light that comes straight", left);
  values->SetUniformf("hooks.turn", 0.7071f);
  left = scene.Brightness(Right) / lit;
  scene.Expect(left < 0.1, "and the cosine of the angle the light turns by", left);
  values->SetUniformi("hooks.scattering", 0);
  scene.ExpectShadow(Left, "a shadow that scatter() leaves alone again");

  // lit() comes after the volumetric model, so the color it gives a sample is the one drawn, in
  // the shadow as out of it.
  values->SetUniformi("hooks.mark", 1);
  scene.Expect(Green(scene, Right), "lit() colors what is lit", 1.0);
  scene.Expect(Green(scene, Left), "lit() colors what is in the shadow", 1.0);
  values->SetUniformi("hooks.mark", 0);
  scene.ExpectShadow(Left, "a shadow that lit() leaves alone again");

  // The light of the camera, followed all the way, is what is left of the ray, and the ray has
  // been through the types already. Through the light volume it draws the same picture.
  scene.Renderer->RemoveAllLights();
  vtkNew<vtkLight> headlight;
  headlight->SetLightTypeToHeadlight();
  scene.Renderer->AddLight(headlight);
  scene.ExpectNoShadow(Left, "a headlight");
  const auto alongRay = vtkWebGPUVolumeTest::Capture(scene.Window);
  scene.Mapper->SetGlobalIlluminationReach(0.999);
  scene.Window->Render();
  const auto lightVolume = vtkWebGPUVolumeTest::Capture(scene.Window);
  scene.Expect(vtkWebGPUVolumeTest::MeanDifference(alongRay, lightVolume) < 2.0,
    "the light volume draws what following the ray does",
    vtkWebGPUVolumeTest::MeanDifference(alongRay, lightVolume));
  scene.Mapper->SetGlobalIlluminationReach(1.0);
  scene.Renderer->RemoveAllLights();
  scene.Renderer->AddLight(scene.Light);

  // Types that do what only a fragment stage can draw as they did before there was a light pass.
  // No light pass can be made of them, so with the volumetric model they still draw, without it,
  // and the coordinator says so once.
  vtkNew<vtkTest::ErrorObserver> said;
  coordinator->AddObserver(vtkCommand::ErrorEvent, said);
  scene.Mapper->SetVolumetricScatteringBlending(0.0);
  shader->SetSlangModule(FragmentOnly);
  shader->SetSlangSpecialization("IVolumeShaderHooks", "FragmentOnly");
  scene.Expect(Green(scene, Right), "types that discard draw", 1.0);
  scene.Expect(!said->GetError(), "and nothing is said of them without the volumetric model", 0.0);
  scene.Mapper->SetVolumetricScatteringBlending(2.0);
  followed = coordinator->GetNumberOfLightPasses();
  scene.Expect(
    Green(scene, Right), "types that discard draw with the volumetric model asked for", 1.0);
  scene.Expect(said->GetError(), "which the coordinator says it draws them without", 1.0);
  said->Clear();
  scene.Window->Render();
  scene.Expect(!said->GetError() && coordinator->GetNumberOfLightPasses() == followed,
    "once, and without a light pass", coordinator->GetNumberOfLightPasses() - followed);

  // It says so again when such types come back after ones that a light pass was made of.
  shader->SetSlangModule(Hooks);
  shader->SetSlangSpecialization("IVolumeShaderHooks", "Shadows");
  scene.Window->Render();
  scene.Expect(!said->GetError() && coordinator->GetNumberOfLightPasses() > followed,
    "types that a light pass is made of leave nothing to say",
    coordinator->GetNumberOfLightPasses() - followed);
  shader->SetSlangModule(FragmentOnly);
  shader->SetSlangSpecialization("IVolumeShaderHooks", "FragmentOnly");
  scene.Window->Render();
  scene.Expect(
    said->GetError(), "and types that discard are told of again when they come back", 1.0);

  return scene.Result;
}
