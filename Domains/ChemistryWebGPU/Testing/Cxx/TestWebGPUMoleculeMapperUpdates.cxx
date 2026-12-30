// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

// The WebGPU molecule mapper keeps the molecule in buffers of the device, and what its own
// settings change is a uniform. This checks that every kind of change reaches the frame, and
// counts the colors that a lookup table maps to see what a change costs.

#include "vtkDataObject.h"
#include "vtkDataSetAttributes.h"
#include "vtkDoubleArray.h"
#include "vtkLookupTable.h"
#include "vtkObjectFactory.h"
#include "vtkPoints.h"
#include "vtkStringFormatter.h"
#include "vtkUnsignedCharArray.h"
#include "vtkUnsignedShortArray.h"
#include "vtkVector.h"
#include "vtkWebGPURenderer.h"

#include "vtkWebGPUMoleculeTestHelpers.h"

#include <string>

namespace
{
// Counts the arrays it maps to colors, and their tuples.
class CountingLookupTable : public vtkLookupTable
{
public:
  static CountingLookupTable* New();
  vtkTypeMacro(CountingLookupTable, vtkLookupTable);
  using vtkLookupTable::MapScalars;
  vtkUnsignedCharArray* MapScalars(
    vtkAbstractArray* scalars, int colorMode, int component, int outputFormat) override
  {
    ++this->Arrays;
    this->Tuples += scalars->GetNumberOfTuples();
    return this->Superclass::MapScalars(scalars, colorMode, component, outputFormat);
  }
  int Arrays = 0;
  vtkIdType Tuples = 0;
};
vtkStandardNewMacro(CountingLookupTable);
}

int TestWebGPUMoleculeMapperUpdates(int, char*[])
{
  using namespace vtkWebGPUMoleculeTest;
  if (!SlangAvailable())
  {
    return VTK_SKIP_RETURN_CODE;
  }
  Checks check;

  // Hydrogen, zinc and neodymium, far apart in a table of colors, at y = -1.5, 0 and 1.5.
  vtkNew<vtkMolecule> chain;
  chain->AppendAtom(1, 0.0, -1.5, 0.0);
  chain->AppendAtom(30, 0.0, 0.0, 0.0);
  chain->AppendAtom(60, 0.0, 1.5, 0.0);
  chain->AppendBond(0, 1, 1);
  chain->AppendBond(1, 2, 1);
  Scene scene(chain);
  vtkNew<CountingLookupTable> table;
  scene.Mapper->SetLookupTable(table);
  Frame frame = scene.Render();
  if (!scene.Impostors())
  {
    std::cerr << "The molecule was drawn with glyphs.\n";
    return EXIT_FAILURE;
  }
  const Color hydrogen = frame.AtPoint(0.0, -1.5);
  const Color zinc = frame.AtPoint(0.0, 0.0);
  const Color neodymium = frame.AtPoint(0.0, 1.5);
  check(table->Arrays > 0, "the atoms are not colored through the lookup table of the mapper");
  check(!hydrogen.Near(zinc) && !zinc.Near(neodymium) && !hydrogen.Near(neodymium),
    "three elements do not have three colors");

  // What does not change the molecule does not map its colors again.
  {
    const int mapped = table->Arrays;
    const Frame again = scene.Render();
    check(frame.Difference(again) == 0, "the same scene drawn twice gives two frames");

    scene.Mapper->SetAtomicRadiusScaleFactor(0.3);
    frame = scene.Render();
    check(Checks::Within(frame.LitInRow(Frame::Pixel(-1.5)), 0.6 * PixelsPerUnit, 2.0),
      "a radius scale factor does not resize the atoms");

    scene.Mapper->SetBondRadius(0.1);
    frame = scene.Render();
    check(Checks::Within(frame.LitInRow(Frame::Pixel(-0.75)), 0.2 * PixelsPerUnit, 2.0),
      "a bond radius does not resize the bonds");

    scene.Mapper->SetBondColorModeToSingleColor();
    scene.Mapper->SetBondColor(250, 250, 10);
    frame = scene.Render();
    check(
      frame.AtPoint(0.0, -0.75).Near({ 250, 250, 10 }), "a bond color does not color the bonds");
    scene.Mapper->SetBondColorModeToDiscreteByAtom();

    scene.Mapper->RenderAtomsOff();
    frame = scene.Render();
    check(Checks::Within(frame.LitInRow(Frame::Pixel(0.0)), 0.2 * PixelsPerUnit, 2.0),
      "bonds without atoms do not reach the middle of the atoms");
    scene.Mapper->RenderAtomsOn();
    scene.Mapper->RenderBondsOff();
    frame = scene.Render();
    check(!frame.AtPoint(0.0, -0.75).Lit() && frame.AtPoint(0.0, 0.0).Near(zinc),
      "atoms without bonds are not drawn alone");
    scene.Mapper->RenderBondsOn();

    scene.Renderer->GetActiveCamera()->SetParallelScale(6.0);
    frame = scene.Render();
    check(Checks::Within(frame.LitInRow(Size / 2), 0.3 * PixelsPerUnit, 2.0),
      "a camera does not resize the atoms");
    scene.LookDownZ();
    check(table->Arrays == mapped,
      "settings of the mapper mapped " + vtk::to_string(table->Arrays - mapped) +
        " arrays to colors again");
  }

  // A molecule changes its arrays in place and says so with its own time.
  {
    chain->SetAtomPosition(2, 1.5, 1.5, 0.0);
    frame = scene.Render();
    check(!frame.AtPoint(0.0, 1.5).Lit() && frame.AtPoint(1.5, 1.5).Near(neodymium),
      "an atom that is moved is not drawn where it is");
    check(frame.AtPoint(0.75, 0.75).Lit(), "the bond of an atom that is moved does not follow");

    chain->SetAtomAtomicNumber(0, 60);
    frame = scene.Render();
    check(frame.AtPoint(0.0, -1.5).Near(neodymium), "an atom that changes element keeps its color");

    chain->SetBondOrder(0, 0);
    frame = scene.Render();
    check(!frame.AtPoint(0.0, -0.75).Lit(), "a bond of order zero is drawn");
    chain->SetBondOrder(0, 1);

    const vtkAtom added = chain->AppendAtom(1, -1.5, 0.0, 0.0);
    chain->AppendBond(1, added.GetId(), 1);
    frame = scene.Render();
    check(frame.AtPoint(-1.5, 0.0).Near(hydrogen) && frame.AtPoint(-0.75, 0.0).Lit(),
      "an atom and a bond that are added are not drawn");
    check(scene.Impostors(), "a molecule that grows is drawn with glyphs");
  }

  // The alpha of a lookup table is the mapper's to set while it maps, as it is vtkMapper's: an
  // application that sets it does not make the molecule translucent, and gets it back.
  {
    table->SetAlpha(0.5);
    chain->Modified();
    frame = scene.Render();
    check(!scene.Actor->HasTranslucentPolygonalGeometry() && frame.AtPoint(0.0, 0.0).Near(zinc),
      "the alpha of the lookup table makes the atoms translucent");
    check(table->GetAlpha() == 0.5, "the lookup table does not get its alpha back");
    table->SetAlpha(1.0);
    chain->Modified();
    frame = scene.Render();
  }

  // The colors of the bonds are an array of the application, which may change it in place.
  // Whether the molecule is translucent changes with it, in both directions.
  {
    vtkNew<vtkUnsignedCharArray> colors;
    colors->SetNumberOfComponents(4);
    colors->SetNumberOfTuples(chain->GetNumberOfBonds());
    colors->FillValue(255);
    scene.Mapper->SetBondColorModeToDiscreteByBond();
    scene.Mapper->SetIndividualBondColors(colors);
    frame = scene.Render();
    check(frame.AtPoint(0.0, -0.75).Near({ 255, 255, 255 }) &&
        !scene.Actor->HasTranslucentPolygonalGeometry(),
      "bonds do not take the colors of their array");
    for (vtkIdType bond = 0; bond < colors->GetNumberOfTuples(); ++bond)
    {
      colors->SetTypedComponent(bond, 3, 128);
    }
    colors->Modified();
    frame = scene.Render();
    // The near and the far side of a bond, each half opaque, over black.
    check(scene.Actor->HasTranslucentPolygonalGeometry() &&
        frame.AtPoint(0.0, -0.75).Near({ 192, 192, 192 }, 8),
      "bonds whose colors become translucent show " + vtk::to_string(frame.AtPoint(0.0, -0.75).R) +
        " of white");
    colors->FillValue(255);
    colors->Modified();
    frame = scene.Render();
    check(!scene.Actor->HasTranslucentPolygonalGeometry() &&
        frame.AtPoint(0.0, -0.75).Near({ 255, 255, 255 }),
      "bonds whose colors become opaque show " + vtk::to_string(frame.AtPoint(0.0, -0.75).R) +
        " of white");
    // Values of one component go through the lookup table of the bonds, whose alpha has no
    // say either. Colors that replace the values do not go through the table that is still
    // there.
    vtkNew<vtkLookupTable> bondTable;
    bondTable->SetRange(0.0, 1.0);
    bondTable->SetAlpha(0.5);
    vtkNew<vtkUnsignedCharArray> values;
    values->SetNumberOfTuples(chain->GetNumberOfBonds());
    values->FillValue(0);
    scene.Mapper->SetBondLookupTable(bondTable);
    scene.Mapper->SetIndividualBondColors(values);
    frame = scene.Render();
    check(!scene.Actor->HasTranslucentPolygonalGeometry() &&
        frame.AtPoint(0.0, -0.75).Near({ 255, 0, 0 }),
      "bonds that go through a lookup table show " + vtk::to_string(frame.AtPoint(0.0, -0.75).R) +
        " of red");
    scene.Mapper->SetIndividualBondColors(colors);
    frame = scene.Render();
    check(!scene.Actor->HasTranslucentPolygonalGeometry() &&
        frame.AtPoint(0.0, -0.75).Near({ 255, 255, 255 }),
      "bonds with colors of their own and a lookup table that is not theirs show " +
        vtk::to_string(frame.AtPoint(0.0, -0.75).R) + " of white");
    scene.Mapper->SetBondLookupTable(nullptr);
    scene.Mapper->SetIndividualBondColors(nullptr);
    scene.Mapper->SetBondColorModeToDiscreteByAtom();
  }

  // Whether an array of four components is colors, or values for the lookup table, is a
  // setting of the mapper. Whether the atoms are translucent changes with it.
  {
    vtkNew<vtkUnsignedCharArray> paint;
    paint->SetName("Paint");
    paint->SetNumberOfComponents(4);
    paint->SetNumberOfTuples(chain->GetNumberOfAtoms());
    paint->FillValue(255);
    for (vtkIdType atom = 0; atom < paint->GetNumberOfTuples(); ++atom)
    {
      paint->SetTypedComponent(atom, 3, 128);
    }
    chain->GetVertexData()->AddArray(paint);
    scene.Mapper->SetInputArrayToProcess(
      0, 0, 0, vtkDataObject::FIELD_ASSOCIATION_VERTICES, "Paint");
    scene.Mapper->RenderBondsOff();
    frame = scene.Render();
    const Color looked = frame.AtPoint(0.0, 0.0);
    check(looked.Lit() && !scene.Actor->HasTranslucentPolygonalGeometry(),
      "atoms whose colors are looked up in a table are translucent");
    scene.Mapper->SetMapScalars(false);
    frame = scene.Render();
    // The near and the far side of an atom, each half opaque, over black.
    check(scene.Actor->HasTranslucentPolygonalGeometry() &&
        frame.AtPoint(0.0, 0.0).Near({ 192, 192, 192 }, 8),
      "atoms that take the colors of their array show " +
        vtk::to_string(frame.AtPoint(0.0, 0.0).R) + " of white");
    scene.Mapper->SetMapScalars(true);
    frame = scene.Render();
    check(!scene.Actor->HasTranslucentPolygonalGeometry() && frame.AtPoint(0.0, 0.0).Near(looked),
      "atoms whose colors are looked up again show " + vtk::to_string(frame.AtPoint(0.0, 0.0).R) +
        " of red");
    scene.Mapper->SetInputArrayToProcess(
      0, 0, 0, vtkDataObject::FIELD_ASSOCIATION_VERTICES, chain->GetAtomicNumberArrayName());
    chain->GetVertexData()->RemoveArray("Paint");
    scene.Mapper->RenderBondsOn();
  }

  // A table that looks colors up by element is asked once per element and not once per atom.
  {
    vtkNew<vtkMolecule> crowd;
    for (int i = 0; i < 2000; ++i)
    {
      crowd->AppendAtom(static_cast<unsigned short>(1 + i % 8), 0.002 * i - 2.0, 0.0, 0.0);
    }
    const vtkIdType tuples = table->Tuples;
    scene.Mapper->SetInputData(crowd);
    frame = scene.Render();
    check(frame.AtPoint(0.0, 0.0).Lit(), "a molecule of many atoms is not drawn");
    check(table->Tuples - tuples < 100,
      "2000 atoms of 8 elements mapped " + vtk::to_string(table->Tuples - tuples) +
        " values to colors");
  }

  // Positions are single precision in the buffers, whatever they are in the molecule.
  {
    vtkNew<vtkPoints> points;
    points->SetDataTypeToDouble();
    points->InsertNextPoint(-1.0, 1.0, 0.0);
    points->InsertNextPoint(1.0, -1.0, 0.0);
    vtkNew<vtkUnsignedShortArray> numbers;
    numbers->SetName("Atomic Numbers");
    numbers->InsertNextValue(30);
    numbers->InsertNextValue(60);
    vtkNew<vtkMolecule> doubles;
    doubles->Initialize(points, numbers, nullptr);
    scene.Mapper->SetInputData(doubles);
    frame = scene.Render();
    check(frame.AtPoint(-1.0, 1.0).Near(zinc) && frame.AtPoint(1.0, -1.0).Near(neodymium),
      "atoms with double precision positions are not drawn where they are");
    check(frame.CountLit() < 2 * 0.3 * 0.3 * 3.3 * PixelsPerUnit * PixelsPerUnit,
      "atoms with double precision positions are drawn elsewhere too");
  }
  scene.Mapper->SetInputData(chain);

  // One mapper draws for every actor that has it, each with its own transform and property.
  {
    vtkNew<vtkActor> second;
    second->SetMapper(scene.Mapper);
    second->GetProperty()->LightingOff();
    second->SetPosition(2.0, 0.0, 0.0);
    second->SetScale(0.5);
    scene.Renderer->AddActor(second);
    scene.Mapper->RenderBondsOff();
    frame = scene.Render();
    check(frame.AtPoint(0.0, 0.0).Near(zinc) && frame.AtPoint(2.0, 0.0).Near(zinc),
      "two actors with one mapper do not both draw the molecule");
    // Each column crosses two atoms of one actor, which are half as large for the second.
    const int first = frame.LitInColumn(Frame::Pixel(0.0));
    const int half = frame.LitInColumn(Frame::Pixel(2.0));
    check(Checks::Within(first, 1.2 * PixelsPerUnit, 3.0) &&
        Checks::Within(half, 0.6 * PixelsPerUnit, 3.0),
      "two actors with one mapper draw atoms " + vtk::to_string(first) + " and " +
        vtk::to_string(half) + " pixels high in all");
    scene.Mapper->RenderBondsOn();
    scene.Renderer->RemoveActor(second);
  }

  // A renderer replays its draw calls from a bundle until something invalidates it. With and
  // without bundles, a change reaches the frame.
  {
    auto* renderer = vtkWebGPURenderer::SafeDownCast(scene.Renderer);
    const Frame bundled = scene.Render();
    renderer->UseRenderBundlesOff();
    const Frame direct = scene.Render();
    check(bundled.Difference(direct) == 0, "a frame from a render bundle differs from one without");
    scene.Mapper->SetAtomicRadiusScaleFactor(0.5);
    const Frame larger = scene.Render();
    renderer->UseRenderBundlesOn();
    const Frame replayed = scene.Render();
    check(larger.Difference(direct) > 0 && larger.Difference(replayed) == 0,
      "a change with render bundles off is lost when they are on again");
    scene.Mapper->RenderBondsOff();
    frame = scene.Render();
    check(!frame.AtPoint(0.0, -0.75).Lit(), "a render bundle still draws bonds that are off");
    scene.Mapper->RenderBondsOn();
  }

  // The lattice is drawn by another mapper, which is not called when the lattice is off.
  {
    chain->SetLattice(
      vtkVector3d(5.0, 0.0, 0.0), vtkVector3d(0.0, 5.0, 0.0), vtkVector3d(0.0, 0.0, 5.0));
    chain->SetLatticeOrigin(vtkVector3d(-2.5, -2.5, -2.5));
    scene.Mapper->RenderLatticeOff();
    const Frame without = scene.Render();
    scene.Mapper->RenderLatticeOn();
    const Frame with = scene.Render();
    check(with.CountLit() > without.CountLit() + 4 * Size / 2,
      "a lattice adds " + vtk::to_string(with.CountLit() - without.CountLit()) + " pixels");
    scene.Mapper->RenderLatticeOff();
    frame = scene.Render();
    check(frame.Difference(without) == 0, "a lattice that is turned off stays in the frame");
  }

  // A window that lets go of its device resources draws the same frame with new ones.
  {
    const Frame before = scene.Render();
    scene.Window->Finalize();
    const Frame after = scene.Render();
    check(scene.Impostors(), "a window that was finalized draws the molecule with glyphs");
    check(before.Difference(after) == 0, "a window that was finalized draws another frame");
  }

  return check.Failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
