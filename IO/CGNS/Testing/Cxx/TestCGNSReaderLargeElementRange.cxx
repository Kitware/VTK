// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "vtkCGNSReader.h"

#include "vtkCellTypeUtilities.h"
#include "vtkIdList.h"
#include "vtkMultiBlockDataSet.h"
#include "vtkNew.h"
#include "vtkTestUtilities.h"
#include "vtkUnstructuredGrid.h"

#include <iostream>
#include <vector>

namespace
{
bool CheckCell(vtkUnstructuredGrid* grid, vtkIdType cellId, int expectedType,
  const std::vector<vtkIdType>& expectedPoints)
{
  if (grid->GetCellType(cellId) != expectedType)
  {
    std::cerr << "Wrong type of cell " << cellId << ". Expected "
              << vtkCellTypeUtilities::GetClassNameFromTypeId(expectedType) << " but got "
              << vtkCellTypeUtilities::GetClassNameFromTypeId(grid->GetCellType(cellId)) << "."
              << std::endl;
    return false;
  }

  vtkNew<vtkIdList> points;
  grid->GetCellPoints(cellId, points);
  bool same = points->GetNumberOfIds() == static_cast<vtkIdType>(expectedPoints.size());
  for (vtkIdType i = 0; same && i < points->GetNumberOfIds(); i++)
  {
    same = points->GetId(i) == expectedPoints[i];
  }

  if (!same)
  {
    std::cerr << "Wrong points of cell " << cellId << ". Expected";
    for (vtkIdType id : expectedPoints)
    {
      std::cerr << " " << id;
    }
    std::cerr << " but got";
    for (vtkIdType i = 0; i < points->GetNumberOfIds(); i++)
    {
      std::cerr << " " << points->GetId(i);
    }
    std::cerr << "." << std::endl;
  }
  return same;
}
}

int TestCGNSReaderLargeElementRange(int argc, char* argv[])
{
  // Dataset contains a TETRA_4 section with ElementRange [1, 1] and a HEXA_8 section with
  // ElementRange [2^31 + 1, 2^31 + 1], both on the 8 points of a unit cube. The start of the
  // second section does not fit in a 32-bit int, which must not change the order of the cells.
  char* fname = vtkTestUtilities::ExpandDataFileName(argc, argv, "Data/LargeElementRange.cgns");
  vtkNew<vtkCGNSReader> reader;
  reader->SetFileName(fname);
  delete[] fname;

  reader->UpdateInformation();
  reader->Update();

  vtkMultiBlockDataSet* dataset = reader->GetOutput();

  if (!dataset)
  {
    std::cerr << "Empty reader output!" << std::endl;
    return EXIT_FAILURE;
  }

  vtkMultiBlockDataSet* base = vtkMultiBlockDataSet::SafeDownCast(dataset->GetBlock(0));
  vtkUnstructuredGrid* zone = base ? vtkUnstructuredGrid::SafeDownCast(base->GetBlock(0)) : nullptr;

  if (!zone)
  {
    std::cerr << "Could not find zone block under base block." << std::endl;
    return EXIT_FAILURE;
  }

  if (zone->GetNumberOfCells() != 2)
  {
    std::cerr << "Wrong number of cells. Expected 2 but got " << zone->GetNumberOfCells() << "."
              << std::endl;
    return EXIT_FAILURE;
  }

  if (!CheckCell(zone, 0, VTK_TETRA, { 0, 1, 3, 4 }) ||
    !CheckCell(zone, 1, VTK_HEXAHEDRON, { 0, 1, 2, 3, 4, 5, 6, 7 }))
  {
    return EXIT_FAILURE;
  }

  return EXIT_SUCCESS;
}
