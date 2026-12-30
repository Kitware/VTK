// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

// The WebGPU molecule mapper draws the glyphs of vtkMoleculeMapper where it cannot draw
// impostors: in a build without Slang, and for an actor whose shader property names a texture
// that is not set. This checks what the mapper owes that path: one warning, nothing left in the
// frame of what is no longer there, and actors that take the other path beside it.

#include "vtkCommand.h"
#include "vtkDataObject.h"
#include "vtkHardwareSelector.h"
#include "vtkIdTypeArray.h"
#include "vtkSelection.h"
#include "vtkSlangShaderManager.h"
#include "vtkStringFormatter.h"
#include "vtkTestErrorObserver.h"
#include "vtkVector.h"
#include "vtkWebGPURenderer.h"
#include "vtkWebGPUShaderProperty.h"

#include "vtkWebGPUMoleculeTestHelpers.h"

#include <string>

namespace
{
const char* Hooks = R"(
module molecule_glyph_hooks;
import slangkit_shading;
import slangkit_hooks;
public struct Ramped : IShaderHooks {
  Texture2D ramp;
  SamplerState rampSampler;
  public override void output(inout FragmentContext f) {
    f.color.rgb = ramp.Sample(rampSampler, float2(0.5f, 0.5f)).rgb;
  }
};
)";

// In a build with Slang, a hook whose texture is not set is what makes an actor draw glyphs.
void DrawGlyphs(vtkActor* actor)
{
  auto* shader = vtkWebGPUShaderProperty::SafeDownCast(actor->GetShaderProperty());
  if (shader != nullptr && vtkSlangShaderManager::IsSlangAvailable())
  {
    shader->SetSlangModule(Hooks);
    shader->SetSlangSpecialization("IShaderHooks", "Ramped");
  }
}
}

int TestWebGPUMoleculeMapperGlyphs(int, char*[])
{
  using namespace vtkWebGPUMoleculeTest;
  Checks check;

  // Two atoms at y = 0 and 2, and the bond between them.
  const auto pair = Chain({ 8, 7 }, 2.0);
  Scene scene(pair);
  auto* mapper = vtkWebGPUMoleculeMapper::SafeDownCast(scene.Mapper);
  auto* renderer = vtkWebGPURenderer::SafeDownCast(scene.Renderer);
  if (mapper == nullptr || renderer == nullptr)
  {
    std::cerr << "This test needs the WebGPU rendering backend.\n";
    return EXIT_FAILURE;
  }
  DrawGlyphs(scene.Actor);
  vtkNew<vtkTest::ErrorObserver> messages;
  scene.Mapper->AddObserver(vtkCommand::WarningEvent, messages);
  scene.Mapper->AddObserver(vtkCommand::ErrorEvent, messages);
  // The glyphs are surfaces, which say on their own that they cannot use the hook either.
  vtkNew<vtkTest::ErrorObserver> surfaces;
  scene.Actor->AddObserver(vtkCommand::WarningEvent, surfaces);

  // A build without Slang draws glyphs and has nothing to say about it.
  const int expected = vtkSlangShaderManager::IsSlangAvailable() ? 1 : 0;

  Frame frame = scene.Render();
  check(!scene.Impostors(), "the molecule is drawn with impostors");
  check(
    frame.AtPoint(0.0, 0.0).Lit() && frame.AtPoint(0.0, 1.0).Lit() && frame.AtPoint(0.0, 2.0).Lit(),
    "the glyphs do not show two atoms and a bond");
  check(!frame.AtPoint(1.0, 1.0).Lit(), "the glyphs are drawn beside the molecule");
  check(expected == 0 ||
      messages->GetWarningMessage().find("Drawing the molecule with glyphs") != std::string::npos,
    "the glyphs are not announced: " + messages->GetWarningMessage());

  // The reason is given once, however many frames are drawn for it.
  scene.Render();
  scene.Render();
  check(messages->GetNumberOfWarnings() == expected && !messages->GetError(),
    "three frames of glyphs gave " + vtk::to_string(messages->GetNumberOfWarnings()) +
      " warnings: " + messages->GetWarningMessage() + messages->GetErrorMessage());

  // A bond of order zero has no cylinder. The renderer replays its draw calls from a bundle,
  // which is where the cylinder of the frame before would stay.
  for (const bool bundles : { true, false })
  {
    renderer->SetUseRenderBundles(bundles);
    scene.Mapper->RenderAtomsOff();
    frame = scene.Render();
    check(frame.AtPoint(0.0, 1.0).Lit(), "a bond without its atoms is not drawn");
    pair->SetBondOrder(0, 0);
    frame = scene.Render();
    check(frame.CountLit() == 0,
      "a bond of order zero is drawn in " + vtk::to_string(frame.CountLit()) + " pixels");
    pair->SetBondOrder(0, 1);
    scene.Mapper->RenderAtomsOn();
    frame = scene.Render();
    check(frame.AtPoint(0.0, 0.0).Lit() && frame.AtPoint(0.0, 1.0).Lit(),
      "a bond and its atoms are not drawn again");
  }
  renderer->UseRenderBundlesOn();

  // A mapper that loses its molecule draws nothing, and draws again when it has one.
  scene.Mapper->SetInputData(nullptr);
  frame = scene.Render();
  check(frame.CountLit() == 0,
    "a mapper with no molecule draws " + vtk::to_string(frame.CountLit()) + " pixels");
  scene.Mapper->SetInputData(pair);
  frame = scene.Render();
  check(frame.AtPoint(0.0, 0.0).Lit() && frame.AtPoint(0.0, 1.0).Lit(),
    "a molecule that is set again is not drawn");
  check(messages->GetNumberOfWarnings() == expected,
    "the same glyphs were announced " + vtk::to_string(messages->GetNumberOfWarnings()) + " times");

  // A ghost atom has no glyph. The atoms after it are still selected by their own ids.
  {
    pair->AllocateAtomGhostArray();
    pair->GetAtomGhostArray()->FillValue(0);
    pair->GetAtomGhostArray()->SetValue(0, 1);
    pair->Modified();
    frame = scene.Render();
    check(!frame.AtPoint(0.4, 0.0).Lit() && frame.AtPoint(0.4, 2.0).Lit(),
      "a ghost atom is drawn, or the atom after it is not");
    vtkNew<vtkHardwareSelector> selector;
    selector->SetFieldAssociation(vtkDataObject::FIELD_ASSOCIATION_POINTS);
    selector->SetRenderer(scene.Renderer);
    selector->SetArea(static_cast<unsigned int>(Frame::Pixel(-0.1)),
      static_cast<unsigned int>(Frame::Pixel(1.9)), static_cast<unsigned int>(Frame::Pixel(0.1)),
      static_cast<unsigned int>(Frame::Pixel(2.1)));
    const auto selection = vtk::TakeSmartPointer(selector->Select());
    vtkNew<vtkIdTypeArray> atoms;
    vtkNew<vtkIdTypeArray> bonds;
    scene.Mapper->GetSelectedAtomsAndBonds(selection, atoms, bonds);
    check(
      atoms->GetNumberOfValues() == 1 && atoms->GetValue(0) == 1 && bonds->GetNumberOfValues() == 0,
      "the atom after a ghost atom selects " + vtk::to_string(atoms->GetNumberOfValues()) +
        " atoms, the first with id " +
        vtk::to_string(atoms->GetNumberOfValues() > 0 ? atoms->GetValue(0) : -1));
    pair->GetAtomGhostArray()->SetValue(0, 0);
    pair->Modified();
  }

  // The lattice has points and cells of its own, which a selection would take for atoms and
  // bonds of the molecule.
  {
    pair->SetLattice(
      vtkVector3d(1.5, 0.0, 0.0), vtkVector3d(0.0, 1.5, 0.0), vtkVector3d(0.0, 0.0, 1.5));
    pair->SetLatticeOrigin(vtkVector3d(1.0, 0.0, -0.75));
    scene.Mapper->RenderLatticeOn();
    frame = scene.Render();
    int lit = 0;
    for (int x = Frame::Pixel(0.9); x < Frame::Pixel(2.6); ++x)
    {
      lit += frame.LitInColumn(x);
    }
    check(lit > PixelsPerUnit, "the lattice is not drawn beside the molecule");
    vtkNew<vtkHardwareSelector> selector;
    selector->SetFieldAssociation(vtkDataObject::FIELD_ASSOCIATION_POINTS);
    selector->SetRenderer(scene.Renderer);
    selector->SetArea(static_cast<unsigned int>(Frame::Pixel(0.9)),
      static_cast<unsigned int>(Frame::Pixel(-2.9)), static_cast<unsigned int>(Frame::Pixel(2.6)),
      static_cast<unsigned int>(Frame::Pixel(2.9)));
    const auto selection = vtk::TakeSmartPointer(selector->Select());
    vtkNew<vtkIdTypeArray> atoms;
    vtkNew<vtkIdTypeArray> bonds;
    scene.Mapper->GetSelectedAtomsAndBonds(selection, atoms, bonds);
    check(atoms->GetNumberOfValues() == 0 && bonds->GetNumberOfValues() == 0,
      "the lattice selects " + vtk::to_string(atoms->GetNumberOfValues()) + " atoms and " +
        vtk::to_string(bonds->GetNumberOfValues()) + " bonds");
    scene.Mapper->RenderLatticeOff();
  }

  // An actor that draws impostors with the same mapper leaves the glyphs of the first alone,
  // in the frame it comes in as in the ones after.
  if (vtkSlangShaderManager::IsSlangAvailable())
  {
    vtkNew<vtkActor> second;
    second->SetMapper(scene.Mapper);
    second->GetProperty()->LightingOff();
    second->SetPosition(1.5, 0.0, 0.0);
    scene.Renderer->AddActor(second);
    for (int i = 0; i < 3; ++i)
    {
      frame = scene.Render();
      check(frame.AtPoint(0.0, 0.0).Lit() && frame.AtPoint(0.0, 1.0).Lit(),
        "the glyphs of an actor are gone from frame " + vtk::to_string(i) +
          " of another actor that draws impostors");
      check(frame.AtPoint(1.5, 0.0).Lit() && frame.AtPoint(1.5, 1.0).Lit(),
        "the impostors of an actor are missing from frame " + vtk::to_string(i) +
          " beside one that draws glyphs");
    }
    check(messages->GetNumberOfWarnings() == expected,
      "glyphs beside impostors were announced " + vtk::to_string(messages->GetNumberOfWarnings()) +
        " times");
    scene.Renderer->RemoveActor(second);
  }

  return check.Failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
