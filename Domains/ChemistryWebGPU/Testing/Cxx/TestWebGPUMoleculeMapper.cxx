// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

// The WebGPU molecule mapper draws an atom as a sphere and a bond as a cylinder that a ray
// through each pixel intersects. Their outlines, depths and colors are known exactly, so this
// measures them in the frame instead of comparing it to a baseline.

#include "vtkDataSetAttributes.h"
#include "vtkFloatArray.h"
#include "vtkMath.h"
#include "vtkPlaneSource.h"
#include "vtkPolyDataMapper.h"
#include "vtkStringFormatter.h"
#include "vtkUnsignedCharArray.h"

#include "vtkWebGPUMoleculeTestHelpers.h"

#include <cmath>
#include <string>

int TestWebGPUMoleculeMapper(int, char*[])
{
  using namespace vtkWebGPUMoleculeTest;
  if (!SlangAvailable())
  {
    return VTK_SKIP_RETURN_CODE;
  }
  Checks check;

  // Two atoms of radius 0.5 two units apart, and a bond of radius 0.24 between them.
  const auto pair = Chain({ 6, 6 }, 2.0);
  Scene scene(pair);
  Frame frame = scene.Render();
  if (std::string(scene.Mapper->GetClassName()) != "vtkWebGPUMoleculeMapper" || !scene.Impostors())
  {
    std::cerr << "The molecule was drawn by a " << scene.Mapper->GetClassName()
              << (scene.Impostors() ? "" : " with glyphs") << ".\n";
    return EXIT_FAILURE;
  }

  // The actor scales the radii as it scales the distances between the atoms.
  for (const double scale : { 1.0, 2.0, 0.5 })
  {
    scene.Actor->SetScale(scale);
    frame = scene.Render();
    const int atom = frame.LitInRow(Frame::Pixel(0.0));
    const int bond = frame.LitInRow(Frame::Pixel(scale));
    check(Checks::Within(atom, scale * PixelsPerUnit, 2.0),
      "an atom is " + vtk::to_string(atom) + " pixels wide at scale " + vtk::to_string(scale));
    check(Checks::Within(bond, 0.48 * scale * PixelsPerUnit, 2.0),
      "a bond is " + vtk::to_string(bond) + " pixels wide at scale " + vtk::to_string(scale));
  }
  scene.Actor->SetScale(1.0);

  // A bond takes the color of each of its atoms up to the middle, or a color of its own.
  {
    const auto water = Chain({ 8, 1 }, 2.0);
    scene.Mapper->SetInputData(water);
    frame = scene.Render();
    const Color oxygen = frame.AtPoint(0.0, 0.0);
    const Color hydrogen = frame.AtPoint(0.0, 2.0);
    check(!oxygen.Near(hydrogen), "two elements have one color");
    check(frame.AtPoint(0.0, 0.9).Near(oxygen) && frame.AtPoint(0.0, 1.1).Near(hydrogen),
      "a bond colored by its atoms does not change color in the middle");

    scene.Mapper->SetBondColorModeToSingleColor();
    scene.Mapper->SetBondColor(20, 200, 90);
    frame = scene.Render();
    check(frame.AtPoint(0.0, 0.9).Near({ 20, 200, 90 }) &&
        frame.AtPoint(0.0, 1.1).Near({ 20, 200, 90 }),
      "a bond does not have the bond color");

    vtkNew<vtkUnsignedCharArray> colors;
    colors->SetNumberOfComponents(3);
    colors->InsertNextTuple3(200, 40, 220);
    scene.Mapper->SetIndividualBondColors(colors);
    scene.Mapper->SetBondColorModeToDiscreteByBond();
    frame = scene.Render();
    check(frame.AtPoint(0.0, 1.0).Near({ 200, 40, 220 }), "a bond does not have its own color");

    scene.Mapper->SetAtomColorMode(vtkMoleculeMapper::SingleColor);
    scene.Mapper->SetAtomColor(255, 128, 64);
    frame = scene.Render();
    check(frame.AtPoint(0.0, 0.0).Near({ 255, 128, 64 }) &&
        frame.AtPoint(0.0, 2.0).Near({ 255, 128, 64 }),
      "an atom does not have the atom color");
    scene.Mapper->SetAtomColorMode(vtkMoleculeMapper::DiscreteByAtom);
    scene.Mapper->SetBondColorModeToDiscreteByAtom();
  }

  // A triple bond is three cylinders side by side, unless the mapper is told to draw one.
  {
    const auto triple = Chain({ 6, 6 }, 2.0, 3);
    scene.Mapper->SetInputData(triple);
    scene.Mapper->SetBondRadius(0.075);
    scene.Actor->SetOrientation(0.0, 0.0, 90.0);
    frame = scene.Render();
    check(frame.RunsInColumn(Frame::Pixel(-1.0)) == 3, "a triple bond is not three cylinders");
    scene.Mapper->UseMultiCylindersForBondsOff();
    frame = scene.Render();
    check(frame.RunsInColumn(Frame::Pixel(-1.0)) == 1, "a bond drawn as one cylinder is not one");
    scene.Mapper->UseMultiCylindersForBondsOn();
    scene.Mapper->SetBondRadius(0.24);
    scene.Actor->SetOrientation(0.0, 0.0, 0.0);
  }

  // A ghost atom belongs to another process, which draws it. Its bonds are drawn here.
  {
    const auto ghost = Chain({ 6, 6 }, 2.0);
    ghost->AllocateAtomGhostArray();
    ghost->GetAtomGhostArray()->SetValue(0, 0);
    ghost->GetAtomGhostArray()->SetValue(1, 1);
    scene.Mapper->SetInputData(ghost);
    frame = scene.Render();
    check(frame.AtPoint(0.0, 0.0).Lit() && frame.AtPoint(0.0, 1.0).Lit(),
      "the atom and the bond beside a ghost atom are not drawn");
    check(!frame.AtPoint(0.4, 2.0).Lit(), "a ghost atom is drawn");
  }

  // The depth of a fragment is that of the sphere where the ray meets it: a polygon in front of
  // one atom leaves the cap of a nearer one showing, as wide as the sphere is at that depth.
  {
    vtkNew<vtkMolecule> stacked;
    stacked->AppendAtom(6, 0.0, 0.0, 0.0);
    stacked->AppendAtom(7, 0.0, 0.0, 1.0);
    vtkNew<vtkFloatArray> radii;
    radii->SetName("radii");
    radii->InsertNextValue(1.f);
    radii->InsertNextValue(0.5f);
    stacked->GetVertexData()->AddArray(radii);
    scene.Mapper->SetInputData(stacked);
    scene.Mapper->SetAtomicRadiusArrayName("radii");
    scene.Mapper->SetAtomicRadiusTypeToCustomArrayRadius();

    vtkNew<vtkPlaneSource> plane;
    plane->SetOrigin(-3.0, -3.0, 1.2);
    plane->SetPoint1(3.0, -3.0, 1.2);
    plane->SetPoint2(-3.0, 3.0, 1.2);
    vtkNew<vtkPolyDataMapper> planeMapper;
    planeMapper->SetInputConnection(plane->GetOutputPort());
    vtkNew<vtkActor> planeActor;
    planeActor->SetMapper(planeMapper);
    planeActor->GetProperty()->SetColor(0.0, 1.0, 0.0);
    planeActor->GetProperty()->LightingOff();
    scene.Renderer->AddActor(planeActor);

    frame = scene.Render();
    const Color cap = frame.AtPoint(0.0, 0.0);
    const Color polygon = frame.AtPoint(-2.0, -2.0);
    check(polygon.Near({ 0, 255, 0 }) && !cap.Near(polygon), "the polygon hides the nearer atom");
    int shown = 0;
    for (int x = 0; x < Size; ++x)
    {
      shown += frame.At(x, Frame::Pixel(0.0)).Near(cap) ? 1 : 0;
    }
    const double expected = 2.0 * std::sqrt(0.5 * 0.5 - 0.2 * 0.2) * PixelsPerUnit;
    check(Checks::Within(shown, expected, 2.0),
      "the cap in front of the polygon is " + vtk::to_string(shown) + " pixels wide and not " +
        vtk::to_string(expected));
    check(frame.AtPoint(0.8, 0.0).Near(polygon), "the atom behind the polygon shows");

    scene.Renderer->RemoveActor(planeActor);
    scene.Mapper->SetAtomicRadiusTypeToUnitRadius();
  }

  // A translucent atom is a shell: its far side shows through its near side, unless the
  // property culls the faces that point away.
  {
    const auto single = Chain({ 6 }, 0.0);
    scene.Mapper->SetInputData(single);
    scene.Mapper->SetAtomColorMode(vtkMoleculeMapper::SingleColor);
    scene.Mapper->SetAtomColor(255, 255, 255);
    scene.Actor->GetProperty()->SetOpacity(0.5);
    frame = scene.Render();
    check(scene.Impostors(), "a translucent molecule is drawn with glyphs");
    check(frame.AtPoint(0.0, 0.0).Near({ 191, 191, 191 }),
      "a translucent atom does not show its two sides");
    scene.Actor->GetProperty()->BackfaceCullingOn();
    frame = scene.Render();
    check(frame.AtPoint(0.0, 0.0).Near({ 128, 128, 128 }),
      "a translucent atom shows the side that is culled");
    scene.Actor->GetProperty()->BackfaceCullingOff();
    scene.Actor->GetProperty()->FrontfaceCullingOn();
    frame = scene.Render();
    check(frame.AtPoint(0.0, 0.0).Near({ 128, 128, 128 }),
      "a translucent atom whose near side is culled shows " +
        vtk::to_string(frame.AtPoint(0.0, 0.0).R) + " of white");
    scene.Actor->GetProperty()->BackfaceCullingOn();
    frame = scene.Render();
    check(frame.CountLit() == 0,
      "a translucent atom with both sides culled is drawn in " + vtk::to_string(frame.CountLit()) +
        " pixels");
    scene.Actor->GetProperty()->SetOpacity(1.0);
    frame = scene.Render();
    check(frame.CountLit() == 0,
      "an opaque atom with both sides culled is drawn in " + vtk::to_string(frame.CountLit()) +
        " pixels");
    scene.Actor->GetProperty()->FrontfaceCullingOff();
    // The near plane goes through the middle of the atom, 20 away from the camera. What is
    // left of the atom is its inside, which is made of faces that point away.
    scene.Renderer->GetActiveCamera()->SetClippingRange(20.0, 40.0);
    frame = scene.Render();
    check(frame.CountLit() == 0,
      "the inside of an atom whose far side is culled is drawn in " +
        vtk::to_string(frame.CountLit()) + " pixels");
    scene.Actor->GetProperty()->BackfaceCullingOff();
    frame = scene.Render();
    check(frame.AtPoint(0.0, 0.0).Near({ 255, 255, 255 }),
      "the inside of an atom that the near plane cuts is not drawn");
    scene.LookDownZ();
    frame = scene.Render();
    check(frame.AtPoint(0.0, 0.0).Near({ 255, 255, 255 }), "an opaque atom is not opaque");

    // In perspective the outline of a sphere is wider than its diameter at its center.
    vtkCamera* camera = scene.Renderer->GetActiveCamera();
    camera->ParallelProjectionOff();
    camera->SetPosition(0.0, 0.0, 2.5);
    camera->SetViewAngle(60.0);
    camera->SetClippingRange(0.1, 10.0);
    frame = scene.Render();
    const double radius = 0.5;
    const double distance = 2.5;
    const double expected = Size * (radius / std::sqrt(distance * distance - radius * radius)) /
      std::tan(vtkMath::RadiansFromDegrees(30.0));
    const int wide = frame.LitInRow(Size / 2);
    const int high = frame.LitInColumn(Size / 2);
    check(Checks::Within(wide, expected, 2.0) && Checks::Within(high, expected, 2.0),
      "an atom in perspective is " + vtk::to_string(wide) + " by " + vtk::to_string(high) +
        " pixels and not " + vtk::to_string(expected));

    // A camera inside an atom sees the inside of it in every pixel.
    camera->SetPosition(0.0, 0.0, 0.2);
    camera->SetClippingRange(0.01, 10.0);
    frame = scene.Render();
    check(frame.CountLit() == Size * Size,
      "a camera inside an atom sees it in " + vtk::to_string(frame.CountLit()) + " pixels of " +
        vtk::to_string(Size * Size));
    scene.LookDownZ();
  }

  // The part of a bond inside an opaque atom is not drawn, because nothing shows it. The near
  // plane cuts open an atom that it goes through, and there the bond shows.
  {
    scene.Mapper->SetInputData(pair);
    scene.Mapper->SetAtomColorMode(vtkMoleculeMapper::SingleColor);
    scene.Mapper->SetAtomColor(255, 0, 0);
    scene.Mapper->SetBondColorModeToSingleColor();
    scene.Mapper->SetBondColor(0, 255, 0);
    // The camera is 20 away from the plane of the atoms.
    scene.Renderer->GetActiveCamera()->SetClippingRange(20.0, 40.0);
    frame = scene.Render();
    check(frame.AtPoint(0.4, 0.0).Near({ 255, 0, 0 }),
      "an atom that the near plane cuts shows " + vtk::to_string(frame.AtPoint(0.4, 0.0).R) +
        " of red inside");
    check(frame.AtPoint(0.0, 0.25).Near({ 0, 255, 0 }),
      "the bond inside an atom that the near plane cuts is not drawn");
    scene.LookDownZ();
    frame = scene.Render();
    check(
      frame.AtPoint(0.0, 0.25).Near({ 255, 0, 0 }) && frame.AtPoint(0.0, 1.0).Near({ 0, 255, 0 }),
      "a whole atom does not hide the end of its bond");
    // With the near sides culled the insides show, and the inside of the bond is nearer than
    // that of the atom it ends in.
    scene.Actor->GetProperty()->FrontfaceCullingOn();
    frame = scene.Render();
    check(
      frame.AtPoint(0.0, 0.25).Near({ 0, 255, 0 }) && frame.AtPoint(0.4, 0.0).Near({ 255, 0, 0 }),
      "an atom whose near side is culled does not show the bond inside it");
    scene.Actor->GetProperty()->FrontfaceCullingOff();
    scene.Mapper->SetBondColorModeToDiscreteByAtom();
  }

  // A ray goes into a translucent bond once and out of it once, wherever the camera is: beside
  // the bond, or off one of its ends with the other end behind it. A ray that grazes the
  // outline goes in and out at one point, which is one side.
  {
    vtkNew<vtkMolecule> upright;
    upright->AppendAtom(6, 0.0, 0.0, 0.0);
    upright->AppendAtom(6, 0.0, 0.0, 2.0);
    upright->AppendBond(0, 1, 1);
    scene.Mapper->RenderAtomsOff();
    scene.Mapper->SetBondColorModeToSingleColor();
    scene.Mapper->SetBondColor(255, 255, 255);
    scene.Actor->GetProperty()->SetOpacity(0.5);
    vtkCamera* camera = scene.Renderer->GetActiveCamera();
    camera->ParallelProjectionOff();
    camera->SetViewAngle(60.0);
    camera->SetClippingRange(0.1, 10.0);
    const auto layers = [&](const std::string& what)
    {
      frame = scene.Render();
      int two = 0;
      int fewer = 0;
      int more = 0;
      for (int y = 0; y < Size; ++y)
      {
        for (int x = 0; x < Size; ++x)
        {
          const Color color = frame.At(x, y);
          two += color.Near({ 191, 191, 191 }) ? 1 : 0;
          fewer += color.Lit() && color.R < 185 ? 1 : 0;
          more += color.R > 197 ? 1 : 0;
        }
      }
      check(two > 100 && more == 0 && fewer <= two / 100,
        what + " shows two sides in " + vtk::to_string(two) + " pixels, more in " +
          vtk::to_string(more) + " and fewer in " + vtk::to_string(fewer));
    };
    scene.Mapper->SetInputData(upright);
    camera->SetFocalPoint(0.0, 0.0, 0.0);
    camera->SetPosition(0.0, 0.0, 3.0);
    layers("a translucent bond seen from an end");
    camera->SetPosition(0.1, 0.05, 3.0);
    layers("a translucent bond seen from beside an end");
    scene.Mapper->SetInputData(pair);
    camera->SetFocalPoint(0.0, 1.0, 0.0);
    camera->SetPosition(0.0, 1.0, 3.0);
    layers("a translucent bond seen from the side");
    camera->SetPosition(0.0, 1.0, 0.6);
    layers("a translucent bond seen from close to its side");
    camera->SetPosition(0.0, 4.0, 1.0);
    layers("a translucent bond seen from off its end and its side");
    scene.Actor->GetProperty()->SetOpacity(1.0);
    scene.Mapper->RenderAtomsOn();
    scene.Mapper->SetBondColorModeToDiscreteByAtom();
    scene.LookDownZ();
  }

  // A view shear turns the rays of a parallel camera away from its axis, and moves the eye of a
  // perspective camera off it. What is in the middle of the view stays there and is seen from
  // the side: an atom and an upright bond are wider and no taller.
  {
    vtkCamera* camera = scene.Renderer->GetActiveCamera();
    const double shear = 1.0;
    const auto alone = Chain({ 6 }, 1.0);
    // `perUnit` is how many pixels one unit of the plane through the middle of the view is.
    const auto widths =
      [&](const std::string& what, double perUnit, double atomWidth, double bondWidth)
    {
      scene.Mapper->SetInputData(alone);
      frame = scene.Render();
      const int row = frame.LitInRow(Frame::Pixel(0.0));
      const int column = frame.LitInColumn(Frame::Pixel(0.0));
      check(scene.Impostors() && Checks::Within(row, atomWidth, 1.5),
        "an atom is " + vtk::to_string(row) + " pixels wide and not " + vtk::to_string(atomWidth) +
          " in " + what);
      check(column >= row / 2 && column < row - 6,
        "an atom is " + vtk::to_string(column) + " pixels tall and " + vtk::to_string(row) +
          " wide in " + what);
      // The outline is whole: as much of it on one side of the middle as on the other.
      int left = 0;
      int right = 0;
      for (int x = 0; x < Size / 2; ++x)
      {
        left += frame.At(x, Frame::Pixel(0.0)).Lit() ? 1 : 0;
        right += frame.At(Size - 1 - x, Frame::Pixel(0.0)).Lit() ? 1 : 0;
      }
      check(std::abs(left - right) <= 3,
        "an atom reaches " + vtk::to_string(left) + " pixels to the left and " +
          vtk::to_string(right) + " to the right in " + what);
      scene.Mapper->SetInputData(pair);
      frame = scene.Render();
      const int bond = frame.LitInRow(static_cast<int>(Size / 2 + perUnit));
      check(Checks::Within(bond, bondWidth, 1.5),
        "a bond is " + vtk::to_string(bond) + " pixels wide and not " + vtk::to_string(bondWidth) +
          " in " + what);
    };
    // Rays that lean over by an angle whose tangent is the shear cross a sphere along a
    // diameter that is longer on the screen by the square root of one plus the shear squared.
    const double stretch = std::sqrt(1.0 + shear * shear);
    camera->SetViewShear(shear, 0.0, 1.0);
    widths("a sheared parallel view", PixelsPerUnit, stretch * PixelsPerUnit,
      0.48 * stretch * PixelsPerUnit);

    // The eye of the perspective camera moves sideways by the shear times its distance, and the
    // screen stays where it is. The two rays from the eye that touch a circle around the middle
    // of the view cross the screen this far apart.
    const double distance = 20.0;
    const double angle = 30.0;
    camera->ParallelProjectionOff();
    camera->SetViewAngle(angle);
    const double perUnit =
      0.5 * Size / (distance * std::tan(vtkMath::RadiansFromDegrees(0.5 * angle)));
    const auto across = [&](double radius)
    {
      const double lean = std::atan(shear);
      const double half = std::asin(radius / (distance * stretch));
      return perUnit * distance * (std::tan(lean + half) - std::tan(lean - half));
    };
    widths("a sheared perspective view", perUnit, across(0.5), across(0.24));
    camera->SetViewShear(0.0, 0.0, 1.0);
    scene.LookDownZ();
  }

  // A molecule with no atoms, and a mapper with no molecule, draw nothing.
  {
    vtkNew<vtkMolecule> empty;
    scene.Mapper->SetInputData(empty);
    frame = scene.Render();
    check(frame.CountLit() == 0, "a molecule with no atoms draws something");
    scene.Mapper->SetInputData(nullptr);
    frame = scene.Render();
    check(frame.CountLit() == 0, "a mapper with no molecule draws something");
    scene.Mapper->SetInputData(pair);
    frame = scene.Render();
    check(frame.AtPoint(0.0, 1.0).Lit(), "a molecule set again is not drawn");
  }

  return check.Failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
