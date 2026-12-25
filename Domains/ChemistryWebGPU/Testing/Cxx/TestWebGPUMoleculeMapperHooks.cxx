// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

// Atoms and bonds are shaded by the Slang program that shades surfaces, so the types that a
// vtkWebGPUShaderProperty selects apply to a molecule too. A vertex modifier sees each atom as
// a point, and the bonds follow their atoms.

#include "vtkCamera.h"
#include "vtkCommand.h"
#include "vtkImageData.h"
#include "vtkProperty.h"
#include "vtkTestErrorObserver.h"
#include "vtkTexture.h"
#include "vtkUniforms.h"
#include "vtkWebGPUShaderProperty.h"

#include "vtkWebGPUMoleculeTestHelpers.h"

#include <string>

namespace
{
const char* Hooks = R"(
module molecule_hooks;
import slangkit_shading;
import slangkit_hooks;
public struct Invert : IShaderHooks {
  public override void output(inout FragmentContext f) { f.color.rgb = 1.f - f.color.rgb; }
};
public struct Shift : IVertexModifier {
  float offset;
  public VertexSample modify(VertexSample v) { v.position.x += offset; return v; }
};
public struct Shove : IShaderHooks {
  float shift;
  public override void position(inout VertexContext v) {
    v.positionClip.x += shift * v.positionClip.w;
  }
};
public struct CutNear : IShaderHooks {
  public override bool clip(inout FragmentContext f) { return f.positionVC.z < -20.f; }
};
public struct FarSides : IShaderHooks {
  public override bool clip(inout FragmentContext f) { return !f.frontFacing; }
};
public struct ByColor : IVertexModifier {
  public VertexSample modify(VertexSample v) { v.position.x += v.color.r; return v; }
};
public struct Ramped : IShaderHooks {
  Texture2D ramp;
  SamplerState rampSampler;
  public override void output(inout FragmentContext f) {
    f.color.rgb = ramp.Sample(rampSampler, float2(0.5f, 0.5f)).rgb;
  }
};
)";

const char* BrokenHooks = R"(
module molecule_hooks_broken;
import slangkit_hooks;
public struct Broken : IShaderHooks {
  public override void color(inout FragmentContext f) { f.diffuseColor = undeclared; }
};
)";

vtkSmartPointer<vtkImageData> Solid(unsigned char r, unsigned char g, unsigned char b)
{
  auto image = vtkSmartPointer<vtkImageData>::New();
  image->SetDimensions(2, 2, 1);
  image->AllocateScalars(VTK_UNSIGNED_CHAR, 3);
  auto* pixels = static_cast<unsigned char*>(image->GetScalarPointer());
  for (int i = 0; i < 4; ++i)
  {
    pixels[3 * i] = r;
    pixels[3 * i + 1] = g;
    pixels[3 * i + 2] = b;
  }
  return image;
}
}

int TestWebGPUMoleculeMapperHooks(int, char*[])
{
  using namespace vtkWebGPUMoleculeTest;
  if (!SlangAvailable())
  {
    return VTK_SKIP_RETURN_CODE;
  }
  Checks check;

  // Two atoms at y = 0 and 2, and the bond between them.
  const auto pair = Chain({ 8, 7 }, 2.0);
  Scene scene(pair);
  vtkNew<vtkTest::ErrorObserver> messages;
  scene.Mapper->AddObserver(vtkCommand::WarningEvent, messages);
  scene.Mapper->AddObserver(vtkCommand::ErrorEvent, messages);
  // The glyphs are surfaces, which say on their own that they cannot use the hook either.
  vtkNew<vtkTest::ErrorObserver> surfaces;
  scene.Actor->AddObserver(vtkCommand::WarningEvent, surfaces);
  const Frame original = scene.Render();
  auto* shader = vtkWebGPUShaderProperty::SafeDownCast(scene.Actor->GetShaderProperty());
  if (shader == nullptr || !scene.Impostors())
  {
    std::cerr
      << "The molecule was drawn with glyphs, or its actor has no WebGPU shader property.\n";
    return EXIT_FAILURE;
  }
  const Color atom = original.AtPoint(0.0, 0.0);
  const Color bond = original.AtPoint(0.0, 0.8);
  const auto inverse = [](const Color& color)
  { return Color{ 255 - color.R, 255 - color.G, 255 - color.B }; };

  // A hook on the color that a fragment ends with.
  shader->SetSlangModule(Hooks);
  shader->SetSlangSpecialization("IShaderHooks", "Invert");
  Frame frame = scene.Render();
  check(scene.Impostors(), "a molecule with a hook is drawn with glyphs");
  check(frame.AtPoint(0.0, 0.0).Near(inverse(atom)) && frame.AtPoint(0.0, 0.8).Near(inverse(bond)),
    "an output hook does not invert the atoms and the bonds");
  shader->RemoveAllSlangSpecializations();
  frame = scene.Render();
  check(frame.Difference(original) == 0, "a hook that is removed leaves its mark");

  // A vertex modifier moves the atoms, and the bonds with them.
  shader->SetSlangSpecialization("IVertexModifier", "Shift");
  shader->GetVertexCustomUniforms()->SetUniformf("vertex.offset", 1.f);
  frame = scene.Render();
  check(!frame.AtPoint(-0.3, 0.0).Lit() && frame.AtPoint(1.0, 0.0).Near(atom),
    "a vertex modifier does not move the atoms");
  check(!frame.AtPoint(0.0, 1.0).Lit() && frame.AtPoint(1.0, 0.8).Near(bond),
    "a vertex modifier does not move the bonds with their atoms");
  shader->GetVertexCustomUniforms()->SetUniformf("vertex.offset", -1.f);
  frame = scene.Render();
  check(frame.AtPoint(-1.0, 0.0).Near(atom) && frame.AtPoint(-1.0, 0.8).Near(bond),
    "a uniform of a vertex modifier does not move the molecule");
  shader->GetVertexCustomUniforms()->RemoveAllUniforms();
  shader->RemoveAllSlangSpecializations();

  // A vertex modifier that goes by the color of an atom moves the bonds of the atom with it,
  // whatever color the bonds have themselves, and the bonds keep that color.
  scene.Mapper->SetAtomColorMode(vtkMoleculeMapper::SingleColor);
  scene.Mapper->SetAtomColor(255, 0, 0);
  scene.Mapper->SetBondColorModeToSingleColor();
  scene.Mapper->SetBondColor(0, 255, 0);
  shader->SetSlangSpecialization("IVertexModifier", "ByColor");
  frame = scene.Render();
  check(scene.Impostors() && frame.AtPoint(1.0, 0.0).Near({ 255, 0, 0 }) &&
      !frame.AtPoint(-0.3, 0.0).Lit(),
    "a vertex modifier does not move the atoms by their color");
  check(frame.AtPoint(1.0, 0.8).Near({ 0, 255, 0 }) && !frame.AtPoint(0.0, 1.0).Lit(),
    "a vertex modifier that goes by the color of the atoms leaves their bond behind");
  scene.Mapper->SetAtomColorMode(vtkMoleculeMapper::DiscreteByAtom);
  scene.Mapper->SetBondColorModeToDiscreteByAtom();
  shader->RemoveAllSlangSpecializations();

  // A position hook moves an atom after it is projected, and the bonds with their atoms. One
  // unit of the molecule is a third of the way from the middle of this view to its edge.
  shader->SetSlangSpecialization("IShaderHooks", "Shove");
  shader->GetVertexCustomUniforms()->SetUniformf("hooks.shift", 1.f / 3.f);
  frame = scene.Render();
  check(scene.Impostors() && !frame.AtPoint(-0.3, 0.0).Lit() && frame.AtPoint(1.0, 0.0).Near(atom),
    "a position hook does not move the atoms");
  check(!frame.AtPoint(0.0, 1.0).Lit() && frame.AtPoint(1.0, 0.8).Near(bond),
    "a position hook does not move the bonds with their atoms");
  {
    // With a perspective camera too: half way from the middle of the view to its edge.
    vtkCamera* camera = scene.Renderer->GetActiveCamera();
    camera->ParallelProjectionOff();
    camera->SetViewAngle(30.0);
    shader->GetVertexCustomUniforms()->SetUniformf("hooks.shift", 0.5f);
    frame = scene.Render();
    check(!frame.At(Size / 2, Size / 2).Lit() && frame.At(3 * Size / 4, Size / 2).Near(atom),
      "a position hook does not move the atoms of a perspective view");
    shader->GetVertexCustomUniforms()->SetUniformf("hooks.shift", 10.f);
    frame = scene.Render();
    check(frame.CountLit() == 0, "a position hook does not move the molecule out of the view");
    scene.LookDownZ();
  }
  shader->GetVertexCustomUniforms()->RemoveAllUniforms();
  shader->RemoveAllSlangSpecializations();

  // A clip hook turns down one hit of a ray and leaves the other. With the halves of the atoms
  // and of the bond that are nearer than their centers cut away, the insides of the far halves
  // show.
  shader->SetSlangSpecialization("IShaderHooks", "CutNear");
  frame = scene.Render();
  check(
    scene.Impostors() && frame.AtPoint(0.0, 0.0).Near(atom) && frame.AtPoint(0.0, 0.8).Near(bond),
    "a clip hook that cuts the near halves away takes the far halves with them");
  // A hook that keeps the far sides draws what a property that culls the near sides draws,
  // with the two together and with a translucent molecule too.
  {
    vtkProperty* property = scene.Actor->GetProperty();
    for (const double opacity : { 1.0, 0.5 })
    {
      const std::string what = opacity < 1.0 ? "a translucent molecule" : "an opaque molecule";
      property->SetOpacity(opacity);
      shader->RemoveAllSlangSpecializations();
      property->FrontfaceCullingOn();
      const Frame culled = scene.Render();
      shader->SetSlangSpecialization("IShaderHooks", "FarSides");
      frame = scene.Render();
      check(frame.CountLit() > 1000 && frame.Difference(culled) == 0,
        "a clip hook that keeps the far sides hides them where the near sides are culled, in " +
          what);
      property->FrontfaceCullingOff();
      frame = scene.Render();
      check(frame.CountLit() > 1000 && frame.Difference(culled) == 0,
        "a clip hook that keeps the far sides does not draw them, in " + what);
    }
    property->SetOpacity(1.0);
  }
  shader->RemoveAllSlangSpecializations();
  check(!messages->GetError() && !messages->GetWarning(),
    "the hooks were reported: " + messages->GetErrorMessage() + messages->GetWarningMessage());
  messages->Clear();

  // A hook whose texture is not set cannot be drawn. The molecule falls back to the glyphs of
  // vtkMoleculeMapper and says so, and comes back when the texture is there.
  shader->SetSlangSpecialization("IShaderHooks", "Ramped");
  frame = scene.Render();
  check(!scene.Impostors(), "a hook with no texture is drawn with impostors");
  check(
    messages->GetWarningMessage().find("Drawing the molecule with glyphs") != std::string::npos &&
      messages->GetWarningMessage().find("hooks.ramp") != std::string::npos,
    "the glyphs and the texture are not announced: " + messages->GetWarningMessage());
  messages->Clear();
  vtkNew<vtkTexture> texture;
  texture->SetInputData(Solid(255, 0, 0));
  shader->SetSlangTexture("hooks.ramp", texture);
  frame = scene.Render();
  check(scene.Impostors(), "a hook whose texture is set is drawn with glyphs");
  check(frame.AtPoint(0.0, 0.0).Near({ 255, 0, 0 }) && frame.AtPoint(0.0, 0.8).Near({ 255, 0, 0 }),
    "a texture of a hook does not color the atoms and the bonds");
  // A translucent molecule shades both sides of an atom in one fragment, and the hook samples
  // its texture for each.
  scene.Actor->GetProperty()->SetOpacity(0.5);
  frame = scene.Render();
  check(scene.Impostors() && !messages->GetWarning() && !messages->GetError(),
    "a translucent molecule with a texture of a hook is drawn with glyphs: " +
      messages->GetWarningMessage() + messages->GetErrorMessage());
  check(frame.AtPoint(0.0, 0.0).R > 100 && frame.AtPoint(0.0, 0.0).G < 12,
    "a texture of a hook does not color the two sides of a translucent atom");
  scene.Actor->GetProperty()->SetOpacity(1.0);
  shader->RemoveAllSlangTextures();
  shader->RemoveAllSlangSpecializations();
  messages->Clear();

  // A hook that does not compile is reported, and the molecule keeps the default types.
  shader->SetSlangModule(BrokenHooks);
  shader->SetSlangSpecialization("IShaderHooks", "Broken");
  frame = scene.Render();
  check(scene.Impostors(), "a hook that does not compile draws the molecule with glyphs");
  check(messages->GetError(), "a hook that does not compile is not reported");
  check(frame.Difference(original) == 0, "a hook that does not compile changes the frame");

  return check.Failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
