// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * Check that datasets are restored with their points, cells, arrays, polyhedron faces and side
 * data.
 */

#include "vtkCellArray.h"
#include "vtkCellType.h"
#include "vtkCellTypeSource.h"
#include "vtkDoubleArray.h"
#include "vtkIdList.h"
#include "vtkIdTypeArray.h"
#include "vtkImageData.h"
#include "vtkNew.h"
#include "vtkPointData.h"
#include "vtkPoints.h"
#include "vtkPolyData.h"
#include "vtkSideData.h"
#include "vtkSphereSource.h"
#include "vtkTestSerDesSession.h"
#include "vtkTestUtilities.h"
#include "vtkUnsignedCharArray.h"
#include "vtkUnstructuredGrid.h"
#include "vtkUnstructuredGridSideMap.h"

#include <algorithm>
#include <cstdlib>
#include <iostream>

namespace
{
#define CHECK(condition)                                                                           \
  if (!(condition))                                                                                \
  {                                                                                                \
    std::cerr << "Line " << __LINE__ << ": check failed: " #condition << std::endl;                \
    return false;                                                                                  \
  }

// Two unit hexahedra side by side along x, expressed as VTK_POLYHEDRON.
vtkSmartPointer<vtkUnstructuredGrid> MakePolyhedralGrid()
{
  // Faces of a hexahedron, in terms of its eight corners in VTK ordering.
  const int hexahedronFaces[6][4] = { { 0, 3, 2, 1 }, { 4, 5, 6, 7 }, { 0, 1, 5, 4 },
    { 1, 2, 6, 5 }, { 2, 3, 7, 6 }, { 3, 0, 4, 7 } };

  vtkNew<vtkPoints> points;
  for (int k = 0; k < 2; ++k)
  {
    for (int j = 0; j < 2; ++j)
    {
      for (int i = 0; i < 3; ++i)
      {
        points->InsertNextPoint(i, j, k);
      }
    }
  }
  vtkNew<vtkCellArray> cells;
  vtkNew<vtkCellArray> faces;
  vtkNew<vtkCellArray> faceLocations;
  vtkNew<vtkUnsignedCharArray> cellTypes;
  for (vtkIdType c = 0; c < 2; ++c)
  {
    const vtkIdType corners[8] = { c, c + 1, c + 4, c + 3, c + 6, c + 7, c + 10, c + 9 };
    cells->InsertNextCell(8, corners);
    cellTypes->InsertNextValue(VTK_POLYHEDRON);
    faceLocations->InsertNextCell(6);
    for (const auto& face : hexahedronFaces)
    {
      faceLocations->InsertCellPoint(faces->InsertNextCell(4));
      for (int corner : face)
      {
        faces->InsertCellPoint(corners[corner]);
      }
    }
  }
  auto grid = vtkSmartPointer<vtkUnstructuredGrid>::New();
  grid->SetPoints(points);
  grid->SetPolyhedralCells(cellTypes, cells, faceLocations, faces);
  return grid;
}

bool TestPolyData()
{
  vtkNew<vtkSphereSource> sphere;
  sphere->Update();
  auto received = vtkTestSerDesSession().Send(sphere->GetOutput());
  CHECK(received);
  CHECK(vtkTestUtilities::CompareDataObjects(sphere->GetOutput(), received));
  return true;
}

// Points that were never set are null in the state, not missing.
bool TestNullPoints()
{
  vtkNew<vtkPolyData> empty;
  vtkTestSerDesSession session;
  CHECK(session.Send(empty.Get()));
  const auto state = session.GetState(empty);
  CHECK(state.contains("Points") && state["Points"].is_null());
  return true;
}

bool TestUnstructuredGrid()
{
  vtkNew<vtkCellTypeSource> source;
  source->Update();
  auto* grid = vtkUnstructuredGrid::SafeDownCast(source->GetOutputDataObject(0));
  CHECK(grid);
  auto received = vtkTestSerDesSession().Send(grid);
  CHECK(received);
  CHECK(vtkTestUtilities::CompareDataObjects(grid, received));
  return true;
}

bool TestImageData()
{
  vtkNew<vtkImageData> image;
  image->SetDimensions(4, 3, 2);
  image->SetOrigin(1, 2, 3);
  image->SetSpacing(0.5, 0.25, 2);
  image->AllocateScalars(VTK_FLOAT, 1);
  for (vtkIdType i = 0; i < image->GetNumberOfPoints(); ++i)
  {
    image->GetPointData()->GetScalars()->SetTuple1(i, 0.5 * i);
  }
  auto received = vtkTestSerDesSession().Send(image.Get());
  CHECK(received);
  CHECK(std::equal(image->GetDimensions(), image->GetDimensions() + 3, received->GetDimensions()));
  CHECK(vtkTestUtilities::CompareDataObjects(image, received));
  return true;
}

// The point count, the cell count and the bounds are the same when the faces of a polyhedron are
// lost, so this compares the faces.
bool TestPolyhedronFaces()
{
  auto grid = MakePolyhedralGrid();
  auto received = vtkTestSerDesSession().Send(grid.Get());
  CHECK(received);
  CHECK(received->GetNumberOfPoints() == grid->GetNumberOfPoints());
  CHECK(received->GetNumberOfCells() == grid->GetNumberOfCells());
  CHECK(received->GetOrientedPolyhedronFaces());
  for (vtkIdType cellId = 0; cellId < grid->GetNumberOfCells(); ++cellId)
  {
    CHECK(received->GetCellType(cellId) == VTK_POLYHEDRON);
    vtkNew<vtkCellArray> faces;
    vtkNew<vtkCellArray> receivedFaces;
    grid->GetPolyhedronFaces(cellId, faces);
    received->GetPolyhedronFaces(cellId, receivedFaces);
    CHECK(receivedFaces->GetNumberOfCells() == faces->GetNumberOfCells());
    for (vtkIdType faceId = 0; faceId < faces->GetNumberOfCells(); ++faceId)
    {
      vtkNew<vtkIdList> face;
      vtkNew<vtkIdList> receivedFace;
      faces->GetCellAtId(faceId, face);
      receivedFaces->GetCellAtId(faceId, receivedFace);
      CHECK(std::equal(face->begin(), face->end(), receivedFace->begin(), receivedFace->end()));
    }
  }
  return true;
}

bool TestSideData(bool authored)
{
  auto grid = MakePolyhedralGrid();
  auto* sides = grid->GetSideMap();
  const vtkIdType numberOfSides = sides->GetNumberOfSides();
  if (authored)
  {
    // A numbering supplied by a reader, here the derived one reversed.
    auto* derivedIds = sides->GetHalfSideToSide();
    vtkNew<vtkIdTypeArray> ids;
    for (vtkIdType i = 0; i < derivedIds->GetNumberOfTuples(); ++i)
    {
      ids->InsertNextValue(numberOfSides - 1 - static_cast<vtkIdType>(derivedIds->GetTuple1(i)));
    }
    sides->SetSideIds(ids, numberOfSides);
  }
  vtkNew<vtkDoubleArray> flux;
  flux->SetName("flux");
  for (vtkIdType i = 0; i < numberOfSides; ++i)
  {
    flux->InsertNextValue(0.5 * i + 1.0);
  }
  grid->GetSideData()->AddArray(flux);

  auto received = vtkTestSerDesSession().Send(grid.Get());
  CHECK(received);
  auto* receivedSides = received->GetSideMap();
  CHECK(receivedSides->GetAuthored() == authored);
  CHECK(receivedSides->GetNumberOfSides() == numberOfSides);
  for (vtkIdType cellId = 0; cellId < grid->GetNumberOfCells(); ++cellId)
  {
    CHECK(receivedSides->GetNumberOfCellSides(cellId) == sides->GetNumberOfCellSides(cellId));
    for (vtkIdType side = 0; side < sides->GetNumberOfCellSides(cellId); ++side)
    {
      CHECK(receivedSides->GetCellSide(cellId, side) == sides->GetCellSide(cellId, side));
    }
  }
  auto* receivedFlux = received->GetSideData()->GetArray("flux");
  CHECK(receivedFlux && vtkTestUtilities::CompareAbstractArray(flux, receivedFlux));
  return true;
}
}

int TestDataSetSerDes(int, char*[])
{
  bool success = true;
  success &= TestPolyData();
  success &= TestNullPoints();
  success &= TestUnstructuredGrid();
  success &= TestImageData();
  success &= TestPolyhedronFaces();
  success &= TestSideData(false);
  success &= TestSideData(true);
  return success ? EXIT_SUCCESS : EXIT_FAILURE;
}
