// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

// A selection of cells must not read what a selection of points drew.
//
// vtkWebGPUHardwareSelector draws a frame of its own for a selection of points,
// with nothing but points in it and their ids in the ids attachment. A selection
// of cells draws nothing and reads the ids of the last frame. When the last frame
// is that of the points, the selector has to draw an ordinary one first, or it
// finds no cell between the points and takes a point id for a cell id on them.
//
// A plane of 4 x 4 quads, and selections of cells before and after selections of
// points with no frame in between: the cells have to be the same.

#include "vtkActor.h"
#include "vtkCamera.h"
#include "vtkDataObject.h"
#include "vtkHardwareSelector.h"
#include "vtkIdTypeArray.h"
#include "vtkNew.h"
#include "vtkPlaneSource.h"
#include "vtkPolyDataMapper.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkSelection.h"
#include "vtkSelectionNode.h"
#include "vtkSmartPointer.h"

#include <cstdlib>
#include <iostream>
#include <vector>

namespace
{
const int Resolution = 4;

// The ids \a selector finds in a square of pixels around the position (\a x, \a y)
// of the plane, which spans [0, Resolution] in both directions.
std::vector<vtkIdType> SelectAt(vtkHardwareSelector* selector, vtkRenderer* renderer,
  int association, double x, double y, int halfWidth)
{
  renderer->SetWorldPoint(x, y, 0.0, 1.0);
  renderer->WorldToDisplay();
  double display[3];
  renderer->GetDisplayPoint(display);
  const int px = static_cast<int>(display[0]);
  const int py = static_cast<int>(display[1]);

  selector->SetRenderer(renderer);
  selector->SetFieldAssociation(association);
  selector->SetArea(px - halfWidth, py - halfWidth, px + halfWidth, py + halfWidth);
  auto selection = vtk::TakeSmartPointer(selector->Select());
  std::vector<vtkIdType> found;
  for (unsigned int i = 0; selection != nullptr && i < selection->GetNumberOfNodes(); ++i)
  {
    auto* ids = vtkIdTypeArray::SafeDownCast(selection->GetNode(i)->GetSelectionList());
    for (vtkIdType j = 0; ids != nullptr && j < ids->GetNumberOfTuples(); ++j)
    {
      found.push_back(ids->GetValue(j));
    }
  }
  return found;
}

bool Check(const std::vector<vtkIdType>& found, vtkIdType expected, const char* what)
{
  if (found.size() == 1 && found[0] == expected)
  {
    std::cout << "passed " << what << "\n";
    return true;
  }
  std::cerr << "ERROR: " << what << ": expected the id " << expected << ", got";
  for (const vtkIdType id : found)
  {
    std::cerr << " " << id;
  }
  std::cerr << (found.empty() ? " nothing\n" : "\n");
  return false;
}
}

int TestSelectorPointsThenCells(int, char*[])
{
  vtkNew<vtkPlaneSource> plane;
  plane->SetOrigin(0.0, 0.0, 0.0);
  plane->SetPoint1(Resolution, 0.0, 0.0);
  plane->SetPoint2(0.0, Resolution, 0.0);
  plane->SetResolution(Resolution, Resolution);

  vtkNew<vtkPolyDataMapper> mapper;
  mapper->SetInputConnection(plane->GetOutputPort());
  vtkNew<vtkActor> actor;
  actor->SetMapper(mapper);

  vtkNew<vtkRenderer> renderer;
  renderer->AddActor(actor);
  vtkNew<vtkRenderWindow> window;
  window->SetMultiSamples(0);
  window->SetSize(300, 300);
  window->AddRenderer(renderer);
  renderer->GetActiveCamera()->ParallelProjectionOn();
  renderer->ResetCamera();
  window->Render();

  // The point (2, 2) in the middle of the plane, and the quad (1, 1) next to it.
  const vtkIdType pointId = 2 + (Resolution + 1) * 2;
  const vtkIdType cellId = 1 + Resolution * 1;
  const int points = vtkDataObject::FIELD_ASSOCIATION_POINTS;
  const int cells = vtkDataObject::FIELD_ASSOCIATION_CELLS;

  bool ok = true;
  {
    vtkNew<vtkHardwareSelector> selector;
    ok &= Check(SelectAt(selector, renderer, cells, 1.5, 1.5, 0), cellId, "a cell after a frame");
  }
  {
    vtkNew<vtkHardwareSelector> selector;
    ok &= Check(SelectAt(selector, renderer, points, 2.0, 2.0, 2), pointId, "a point");
  }
  {
    // Between the points, where the frame of the point selection is empty.
    vtkNew<vtkHardwareSelector> selector;
    ok &= Check(
      SelectAt(selector, renderer, cells, 1.5, 1.5, 0), cellId, "a cell after a point selection");
  }
  {
    // One selector for both, and a second selection of cells that needs no frame.
    vtkNew<vtkHardwareSelector> selector;
    ok &= Check(SelectAt(selector, renderer, points, 2.0, 2.0, 2), pointId, "a point again");
    ok &= Check(SelectAt(selector, renderer, cells, 1.5, 1.5, 0), cellId,
      "a cell from the selector that selected the point");
    ok &= Check(SelectAt(selector, renderer, cells, 2.5, 1.5, 0), cellId + 1, "the cell beside it");
  }
  {
    // On the point itself, where its id would be taken for that of a cell. The four quads
    // around the point are 5, 6, 9 and 10; the point is 12.
    vtkNew<vtkHardwareSelector> selector;
    ok &= Check(SelectAt(selector, renderer, points, 2.0, 2.0, 2), pointId, "a point once more");
    const std::vector<vtkIdType> around = SelectAt(selector, renderer, cells, 2.0, 2.0, 2);
    bool onlyNeighbors = !around.empty();
    for (const vtkIdType id : around)
    {
      onlyNeighbors &= (id == 5 || id == 6 || id == 9 || id == 10);
    }
    if (!onlyNeighbors)
    {
      std::cerr << "ERROR: the cells around the point: expected some of 5 6 9 10, got";
      for (const vtkIdType id : around)
      {
        std::cerr << " " << id;
      }
      std::cerr << (around.empty() ? " nothing\n" : "\n");
    }
    else
    {
      std::cout << "passed the cells around the point\n";
    }
    ok &= onlyNeighbors;
  }
  return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}
