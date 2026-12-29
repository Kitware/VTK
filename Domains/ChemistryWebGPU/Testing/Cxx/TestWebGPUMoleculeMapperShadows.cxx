// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

// With vtkRenderer::UseShadows, the impostors of the WebGPU molecule mapper cast shadows and
// receive them, as the surfaces of the renderer do. An atom and a bond are in the shadow map of
// a light where that light sees them, which is not where the camera does, and a shadow that
// falls on an atom darkens it unless the actor or a shadow() hook says otherwise.

#include "vtkCamera.h"
#include "vtkInformation.h"
#include "vtkInformationIntegerKey.h"
#include "vtkLight.h"
#include "vtkPlaneSource.h"
#include "vtkPolyDataMapper.h"
#include "vtkProperty.h"
#include "vtkStringFormatter.h"
#include "vtkWebGPUShaderProperty.h"

#include "vtkWebGPUMoleculeTestHelpers.h"

#include <string>

namespace
{
const char* Hooks = R"(
module molecule_shadow_hooks;
import slangkit_hooks;
public struct Unshadowed : IShaderHooks {
  public override void shadow(inout ShadowContext s) {
    if (s.mapped)
      s.visibility = 1.f;
  }
};
)";
}

int TestWebGPUMoleculeMapperShadows(int, char*[])
{
  using namespace vtkWebGPUMoleculeTest;
  if (!SlangAvailable())
  {
    return VTK_SKIP_RETURN_CODE;
  }
  Checks check;

  // The light shines along (-1, 0, -1), so what is at a height of z above the floor has its
  // shadow z to the left of it for the camera, which looks down the z axis. Atom 0 is at the
  // origin, atom 1 between the light and the top of atom 0, and atom 2 is bonded to atom 0.
  vtkNew<vtkMolecule> molecule;
  molecule->AppendAtom(8, 0.0, 0.0, 0.0);
  molecule->AppendAtom(8, 1.5, 0.0, 2.0);
  molecule->AppendAtom(8, 0.0, 2.0, 0.0);
  molecule->AppendBond(0, 2, 1);
  Scene scene(molecule);
  if (vtkWebGPUMoleculeMapper::SafeDownCast(scene.Mapper) == nullptr)
  {
    std::cerr << "This test needs the WebGPU rendering backend.\n";
    return EXIT_FAILURE;
  }
  scene.Actor->GetProperty()->LightingOn();
  vtkNew<vtkInformation> keys;
  scene.Actor->SetPropertyKeys(keys);

  vtkNew<vtkPlaneSource> plane;
  plane->SetOrigin(-5.0, -5.0, -2.0);
  plane->SetPoint1(5.0, -5.0, -2.0);
  plane->SetPoint2(-5.0, 5.0, -2.0);
  vtkNew<vtkPolyDataMapper> floorMapper;
  floorMapper->SetInputConnection(plane->GetOutputPort());
  vtkNew<vtkActor> floor;
  floor->SetMapper(floorMapper);
  scene.Renderer->AddActor(floor);

  vtkNew<vtkLight> light;
  light->SetLightTypeToSceneLight();
  light->SetFocalPoint(0.0, 0.0, 0.0);
  light->SetPosition(6.0, 0.0, 6.0);
  scene.Renderer->AddLight(light);

  // Where the floor shows, in the units of the molecule: in the shadow of atom 0, in that of
  // the bond, and beside each of them.
  const double atomShadow[2] = { -2.0, 0.0 };
  const double bondShadow[2] = { -2.0, 1.0 };
  const double besideAtom[2] = { -2.0, -1.2 };
  const double besideBond[2] = { -1.3, 1.0 };

  // A directional light draws its shadow map in parallel projection, and a spot light in
  // perspective. From (6, 0, 6) the spot light throws the shadows of atom 0 and of the bond
  // around the same places.
  for (const bool spot : { false, true })
  {
    const std::string name = spot ? "a spot light" : "a directional light";
    light->SetPositional(spot);
    light->SetConeAngle(spot ? 30.0 : 180.0);

    scene.Renderer->UseShadowsOff();
    Frame frame = scene.Render();
    check(scene.Impostors(), "the molecule is not drawn with impostors");
    check(frame.AtPoint(atomShadow[0], atomShadow[1]).Lit() &&
        frame.AtPoint(bondShadow[0], bondShadow[1]).Lit() && frame.AtPoint(0.0, 0.0).Lit() &&
        frame.AtPoint(0.0, 2.0).Lit(),
      "without shadows, " + name + " does not light the floor and the atoms");

    scene.Renderer->UseShadowsOn();
    frame = scene.Render();
    check(scene.Impostors(), "with shadows, the molecule is not drawn with impostors");
    check(
      !frame.AtPoint(atomShadow[0], atomShadow[1]).Lit(), "an atom casts no shadow from " + name);
    check(
      !frame.AtPoint(bondShadow[0], bondShadow[1]).Lit(), "a bond casts no shadow from " + name);
    check(frame.AtPoint(besideAtom[0], besideAtom[1]).Lit() &&
        frame.AtPoint(besideBond[0], besideBond[1]).Lit() && frame.AtPoint(2.0, -2.0).Lit(),
      "the floor beside the shadows of " + name + " is dark");
    check(!frame.AtPoint(0.0, 0.0).Lit(),
      "the atom behind another one is lit by " + name + ": " +
        vtk::to_string(frame.AtPoint(0.0, 0.0).R));
    check(frame.AtPoint(0.0, 2.0).Lit() && frame.AtPoint(0.0, 1.0).Lit(),
      "an atom and a bond that nothing shadows are dark under " + name);
    if (!spot)
    {
      // The shadow of a sphere of radius 0.5 reaches 0.5 across the light and 0.71 along it.
      // That of atom 1, which is two units higher, lies 0.5 further.
      check(!frame.AtPoint(-2.0, -0.35).Lit() && frame.AtPoint(-2.0, -0.65).Lit(),
        "the shadow of an atom is not as wide as the atom");
      check(!frame.AtPoint(-1.45, -0.2).Lit() && frame.AtPoint(-1.1, -0.2).Lit(),
        "the shadow of an atom does not end where it should along the light");
      check(!frame.AtPoint(-2.95, -0.2).Lit(), "the atom above the others casts no shadow");
    }

    // The shadow maps are drawn from the light, so they are kept when the camera moves, and
    // the frame still finds each shadow where it is.
    vtkCamera* camera = scene.Renderer->GetActiveCamera();
    camera->SetFocalPoint(-0.5, 0.0, 0.0);
    camera->SetPosition(-0.5, 0.0, 20.0);
    frame = scene.Render();
    check(!frame.AtPoint(atomShadow[0] + 0.5, atomShadow[1]).Lit() &&
        frame.AtPoint(besideAtom[0] + 0.5, besideAtom[1]).Lit() && !frame.AtPoint(0.5, 0.0).Lit() &&
        frame.AtPoint(0.5, 2.0).Lit(),
      "the shadows of " + name + " do not stay in place when the camera moves");
    scene.LookDownZ();

    // An actor that does not receive shadows still casts them.
    keys->Set(vtkProp::SHADOW_RECEIVER(), 0);
    frame = scene.Render();
    check(frame.AtPoint(0.0, 0.0).Lit(), "an actor that receives no shadows is shadowed");
    check(!frame.AtPoint(atomShadow[0], atomShadow[1]).Lit(),
      "an actor that receives no shadows casts none");
    keys->Remove(vtkProp::SHADOW_RECEIVER());

    // Nor does one that does not cast them receive fewer: the floor is lit where its shadow
    // was, and atom 0 is no longer behind an atom that casts one.
    keys->Set(vtkProp::SHADOW_OCCLUDER(), 0);
    frame = scene.Render();
    check(frame.AtPoint(atomShadow[0], atomShadow[1]).Lit() && frame.AtPoint(0.0, 0.0).Lit(),
      "an actor that casts no shadows casts one from " + name);
    keys->Remove(vtkProp::SHADOW_OCCLUDER());

    // The shadow maps follow an atom that moves.
    molecule->SetAtomPosition(1, 1.5, -2.5, 2.0);
    frame = scene.Render();
    check(frame.AtPoint(0.0, 0.0).Lit(),
      "an atom stays in the shadow of an atom that moved away under " + name);
    check(!frame.AtPoint(atomShadow[0], atomShadow[1]).Lit(),
      "the shadow of an atom is lost when another atom moves");
    molecule->SetAtomPosition(1, 1.5, 0.0, 2.0);
  }

  // The shadow() hook of a shader property sees the shadow that falls on an atom, and may
  // change how much of the light it leaves.
  light->PositionalOff();
  auto* shader = vtkWebGPUShaderProperty::SafeDownCast(scene.Actor->GetShaderProperty());
  if (shader == nullptr)
  {
    std::cerr << "The actor has no vtkWebGPUShaderProperty.\n";
    return EXIT_FAILURE;
  }
  Frame frame = scene.Render();
  check(!frame.AtPoint(0.0, 0.0).Lit(), "the atom behind another one is lit before the hook");
  shader->SetSlangModule(Hooks);
  shader->SetSlangSpecialization("IShaderHooks", "Unshadowed");
  frame = scene.Render();
  check(scene.Impostors(), "the molecule with a shadow() hook is not drawn with impostors");
  check(frame.AtPoint(0.0, 0.0).Lit(), "the shadow() hook does not see the shadow on an atom");
  check(!frame.AtPoint(atomShadow[0], atomShadow[1]).Lit(),
    "an atom with a shadow() hook casts no shadow");

  // Without shadows the renderer binds no shadow maps, and the program reads none.
  scene.Renderer->UseShadowsOff();
  frame = scene.Render();
  check(scene.Impostors() && frame.AtPoint(atomShadow[0], atomShadow[1]).Lit() &&
      frame.AtPoint(0.0, 0.0).Lit(),
    "the shadows stay when they are turned off");

  return check.Failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
