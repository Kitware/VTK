// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

// A hardware selection reads the id of the atom or bond behind each pixel. The WebGPU molecule
// mapper writes them from the same fragments that color the frame, so what is selected is
// what is seen: the atoms in front, the bonds between them, and no ghost atom.

#include "vtkDataObject.h"
#include "vtkHardwareSelector.h"
#include "vtkIdTypeArray.h"
#include "vtkSelection.h"
#include "vtkSmartPointer.h"
#include "vtkVector.h"

#include "vtkWebGPUMoleculeTestHelpers.h"

#include <algorithm>
#include <sstream>
#include <string>
#include <vector>

namespace
{
using vtkWebGPUMoleculeTest::Frame;
using vtkWebGPUMoleculeTest::Scene;

struct Picked
{
  std::vector<vtkIdType> Atoms;
  std::vector<vtkIdType> Bonds;

  std::string Describe() const
  {
    std::ostringstream text;
    text << "atoms {";
    for (const vtkIdType atom : this->Atoms)
    {
      text << " " << atom;
    }
    text << " } bonds {";
    for (const vtkIdType bond : this->Bonds)
    {
      text << " " << bond;
    }
    text << " }";
    return text.str();
  }
};

// What a selection of the pixels between two points of the z = 0 plane holds.
Picked Select(Scene& scene, double x0, double y0, double x1, double y1)
{
  vtkNew<vtkHardwareSelector> selector;
  selector->SetFieldAssociation(vtkDataObject::FIELD_ASSOCIATION_POINTS);
  selector->SetRenderer(scene.Renderer);
  selector->SetArea(static_cast<unsigned int>(Frame::Pixel(x0)),
    static_cast<unsigned int>(Frame::Pixel(y0)), static_cast<unsigned int>(Frame::Pixel(x1)),
    static_cast<unsigned int>(Frame::Pixel(y1)));
  const auto selection = vtk::TakeSmartPointer(selector->Select());
  vtkNew<vtkIdTypeArray> atoms;
  vtkNew<vtkIdTypeArray> bonds;
  scene.Mapper->GetSelectedAtomsAndBonds(selection, atoms, bonds);
  Picked picked;
  picked.Atoms.assign(atoms->GetPointer(0), atoms->GetPointer(0) + atoms->GetNumberOfValues());
  picked.Bonds.assign(bonds->GetPointer(0), bonds->GetPointer(0) + bonds->GetNumberOfValues());
  std::sort(picked.Atoms.begin(), picked.Atoms.end());
  std::sort(picked.Bonds.begin(), picked.Bonds.end());
  return picked;
}
}

int TestWebGPUMoleculeMapperSelection(int, char*[])
{
  using namespace vtkWebGPUMoleculeTest;
  if (!SlangAvailable())
  {
    return VTK_SKIP_RETURN_CODE;
  }
  Checks check;

  // Four atoms one and a half units apart along y, starting below the middle of the view. The
  // last one is a ghost.
  const auto chain = Chain({ 6, 7, 8, 6 }, 1.5);
  chain->AllocateAtomGhostArray();
  chain->GetAtomGhostArray()->FillValue(0);
  chain->GetAtomGhostArray()->SetValue(3, 1);
  Scene scene(chain);
  scene.Actor->SetPosition(0.0, -2.25, 0.0);
  scene.Mapper->SetAtomicRadiusScaleFactor(0.4);
  scene.Mapper->SetBondRadius(0.15);
  const Frame before = scene.Render();
  if (!scene.Impostors())
  {
    std::cerr << "The molecule was drawn with glyphs.\n";
    return EXIT_FAILURE;
  }

  const auto expect = [&check](const Picked& picked, const std::vector<vtkIdType>& atoms,
                        const std::vector<vtkIdType>& bonds, const std::string& what) {
    check(picked.Atoms == atoms && picked.Bonds == bonds, what + " selects " + picked.Describe());
  };

  // The atoms are at y = -2.25, -0.75, 0.75 and 2.25.
  expect(Select(scene, -0.2, -2.4, 0.2, -2.1), { 0 }, {}, "the middle of the first atom");
  expect(Select(scene, -0.2, -0.9, 0.2, -0.6), { 1 }, {}, "the middle of the second atom");
  expect(Select(scene, -0.1, -1.6, 0.1, -1.4), {}, { 0 }, "the middle of the first bond");
  expect(Select(scene, -0.1, -0.1, 0.1, 0.1), {}, { 1 }, "the middle of the second bond");
  expect(Select(scene, 0.25, 2.15, 0.35, 2.35), {}, {}, "the side of a ghost atom");
  expect(Select(scene, -0.1, 1.4, 0.1, 1.6), {}, { 2 }, "the bond of a ghost atom");
  expect(Select(scene, -2.9, -2.9, 2.9, 2.9), { 0, 1, 2 }, { 0, 1, 2 }, "the whole view");
  expect(Select(scene, 1.0, -2.9, 2.9, 2.9), {}, {}, "the background");

  // A translucent molecule is selected as an opaque one is.
  scene.Actor->GetProperty()->SetOpacity(0.4);
  scene.Render();
  expect(Select(scene, -0.2, -0.9, 0.2, -0.6), { 1 }, {}, "a translucent atom");
  expect(Select(scene, -0.1, -0.1, 0.1, 0.1), {}, { 1 }, "a translucent bond");
  scene.Actor->GetProperty()->SetOpacity(1.0);

  scene.Actor->PickableOff();
  expect(Select(scene, -2.9, -2.9, 2.9, 2.9), {}, {}, "an actor that is not pickable");
  scene.Actor->PickableOn();

  // A ghost atom takes no id from the atoms after it.
  chain->GetAtomGhostArray()->SetValue(0, 1);
  chain->Modified();
  scene.Render();
  expect(Select(scene, -0.2, -0.9, 0.2, -0.6), { 1 }, {}, "the atom after a ghost atom");
  expect(Select(scene, -2.9, -2.9, 2.9, 2.9), { 1, 2 }, { 0, 1, 2 }, "the view of two ghost atoms");
  chain->GetAtomGhostArray()->SetValue(0, 0);
  chain->Modified();
  scene.Render();

  // The lattice is drawn with the molecule and is neither atoms nor bonds. Its points and cells
  // have ids of their own, which a selection would take for atoms and bonds.
  {
    chain->SetLattice(
      vtkVector3d(1.5, 0.0, 0.0), vtkVector3d(0.0, 1.5, 0.0), vtkVector3d(0.0, 0.0, 1.5));
    chain->SetLatticeOrigin(vtkVector3d(1.0, 0.0, -0.75));
    scene.Mapper->RenderLatticeOn();
    const Frame drawn = scene.Render();
    int lit = 0;
    for (int x = Frame::Pixel(0.9); x < Frame::Pixel(2.6); ++x)
    {
      lit += drawn.LitInColumn(x);
    }
    check(lit > PixelsPerUnit, "the lattice is not drawn beside the molecule");
    expect(Select(scene, 0.9, -2.9, 2.6, 2.9), {}, {}, "the lattice");
    expect(Select(scene, -2.9, -2.9, 2.9, 2.9), { 0, 1, 2 }, { 0, 1, 2 },
      "the whole view with a lattice");
    scene.Mapper->RenderLatticeOff();
  }

  // A selection leaves the frame as it was.
  const Frame after = scene.Render();
  check(before.Difference(after) <= 1, "the frame after selections differs from the one before");

  return check.Failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
