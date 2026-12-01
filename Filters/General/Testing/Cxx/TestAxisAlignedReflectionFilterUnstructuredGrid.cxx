// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

// This tests vtkAxisAlignedReflectionFilter on unstructured grids. The output
// holds the input, with CopyInput, then its reflection, each in its own
// partitioned dataset.

#include "vtkAxisAlignedReflectionFilter.h"
#include "vtkCellData.h"
#include "vtkCellType.h"
#include "vtkDoubleArray.h"
#include "vtkIdList.h"
#include "vtkNew.h"
#include "vtkPartitionedDataSetCollection.h"
#include "vtkPointData.h"
#include "vtkUnstructuredGrid.h"

#include <array>
#include <iostream>

#define AssertMacro(b, cell)                                                                       \
  do                                                                                               \
  {                                                                                                \
    if (!(b))                                                                                      \
    {                                                                                              \
      std::cerr << "Failed to reflect " << cell << " on line " << __LINE__ << std::endl;           \
      return EXIT_FAILURE;                                                                         \
    }                                                                                              \
  } while (false)

namespace
{
// Returns the reflection of the input, the last dataset of the output.
vtkUnstructuredGrid* GetReflection(vtkAxisAlignedReflectionFilter* filter)
{
  auto output = vtkPartitionedDataSetCollection::SafeDownCast(filter->GetOutput());
  return vtkUnstructuredGrid::SafeDownCast(
    output->GetPartition(output->GetNumberOfPartitionedDataSets() - 1, 0));
}
}

int TestAxisAlignedReflectionFilterUnstructuredGrid(int, char*[])
{
  vtkNew<vtkUnstructuredGrid> pyramid;
  {
    vtkNew<vtkPoints> points;
    points->InsertNextPoint(-1, -1, -1);
    points->InsertNextPoint(1, -1, -1);
    points->InsertNextPoint(1, 1, -1);
    points->InsertNextPoint(-1, 1, -1);
    points->InsertNextPoint(0, 0, 1);
    pyramid->SetPoints(points);

    vtkPointData* pd = pyramid->GetPointData();
    vtkNew<vtkDoubleArray> array;
    array->SetNumberOfComponents(3);
    double tuple[3] = { 1, 1, 13 };
    for (int i = 0; i < 5; i++)
    {
      array->InsertNextTuple(tuple);
    }
    pd->AddArray(array);

    vtkNew<vtkDoubleArray> tensor;
    tensor->SetNumberOfComponents(9);
    double tensorTuple[9] = { 1, 1, 7, 1, 1, 1, 1, 1, 1 };
    for (int i = 0; i < 5; i++)
    {
      tensor->InsertNextTuple(tensorTuple);
    }
    pd->SetTensors(tensor);

    vtkCellData* cd = pyramid->GetCellData();
    vtkNew<vtkDoubleArray> symTensor;
    symTensor->SetNumberOfComponents(6);
    double symTensorTuple[6] = { 1, 1, 1, 1, 17, 1 };
    symTensor->InsertNextTuple(symTensorTuple);
    cd->AddArray(symTensor);
  }
  vtkNew<vtkIdList> verts;
  for (vtkIdType i = 0; i < 5; i++)
  {
    verts->InsertNextId(i);
  }
  pyramid->InsertNextCell(VTK_PYRAMID, verts);

  for (int i = 0; i < 2; i++)
  {
    vtkNew<vtkAxisAlignedReflectionFilter> reflectionFilter;
    reflectionFilter->SetInputData(pyramid);
    reflectionFilter->SetCopyInput(i == 1);
    reflectionFilter->SetReflectAllInputArrays(i == 1);
    reflectionFilter->SetPlaneModeToZMin();
    reflectionFilter->Update();
    auto pyramidOutput =
      vtkPartitionedDataSetCollection::SafeDownCast(reflectionFilter->GetOutput());
    AssertMacro(pyramidOutput->GetNumberOfPartitionedDataSets() == 1u + i, "pyramid");

    vtkUnstructuredGrid* pyramid1 = GetReflection(reflectionFilter);
    AssertMacro(pyramid1->GetNumberOfCells() == 1, "pyramid");
    AssertMacro(pyramid1->GetPointData()->GetTensors()->GetComponent(0, 2) == -7, "pyramid");
    if (i == 1)
    {
      AssertMacro(pyramid1->GetPointData()->GetArray(0)->GetComponent(0, 2) == -13, "pyramid");
      AssertMacro(pyramid1->GetCellData()->GetArray(0)->GetComponent(0, 4) == -17, "pyramid");
    }

    vtkNew<vtkIdList> cellIds;
    pyramid1->GetCellPoints(0, cellIds);
    AssertMacro(cellIds->GetId(4) == 4, "pyramid");
    for (int j = 0; j < 4; j++)
    {
      int next = cellIds->GetId((j + 1) % 4);
      int nextExpected = (cellIds->GetId(j) + 3) % 4;
      AssertMacro(next == nextExpected, "pyramid");
    }
  }

  // Testing reflection of a quad and its triangulation
  vtkNew<vtkUnstructuredGrid> quad;
  vtkNew<vtkPoints> quadPoints;
  quadPoints->InsertNextPoint(0.0, 0.0, 0.0);
  quadPoints->InsertNextPoint(1.0, 0.0, 0.0);
  quadPoints->InsertNextPoint(0.0, 1.0, 0.0);
  quadPoints->InsertNextPoint(1.0, 1.0, 0.0);
  quad->SetPoints(quadPoints);
  vtkNew<vtkIdList> quadVerts;
  for (vtkIdType i = 0; i < 4; i++)
  {
    quadVerts->InsertNextId(i);
  }
  quad->InsertNextCell(VTK_QUAD, quadVerts);

  vtkNew<vtkAxisAlignedReflectionFilter> quadReflectionFilter;
  quadReflectionFilter->SetInputData(quad);
  quadReflectionFilter->SetCopyInput(false);
  quadReflectionFilter->SetReflectAllInputArrays(true);
  quadReflectionFilter->SetPlaneModeToXMin();
  quadReflectionFilter->Update();
  vtkUnstructuredGrid* reflectedQuad = GetReflection(quadReflectionFilter);

  // Verify positions of reflected vertices
  const std::array<std::array<double, 3>, 4> quadExpectedPoints = { { { 0.0, 0.0, 0.0 },
    { -1.0, 0.0, 0.0 }, { 0.0, 1.0, 0.0 }, { -1.0, 1.0, 0.0 } } };
  double pt[3];
  for (vtkIdType i = 0; i < 4; i++)
  {
    reflectedQuad->GetPoint(i, pt);
    AssertMacro(pt[0] == quadExpectedPoints[i][0] && pt[1] == quadExpectedPoints[i][1] &&
        pt[2] == quadExpectedPoints[i][2],
      "quad");
  }

  // Verify cell points IDs
  vtkNew<vtkIdList> cellPtIds;
  reflectedQuad->GetCellPoints(0, cellPtIds);
  AssertMacro(cellPtIds->GetId(0) == 0 && cellPtIds->GetId(1) == 3 && cellPtIds->GetId(2) == 2 &&
      cellPtIds->GetId(3) == 1,
    "quad");

  // Test reflection of a triangle strip with even number of triangles
  vtkNew<vtkUnstructuredGrid> strip;
  vtkNew<vtkPoints> stripPoints;
  stripPoints->InsertNextPoint(0.0, 0.0, -0.25);
  stripPoints->InsertNextPoint(-1.0, 0.0, -0.25);
  stripPoints->InsertNextPoint(-1.0, 0.0, -1.0);
  stripPoints->InsertNextPoint(0.0, -0.5, -0.25);
  stripPoints->InsertNextPoint(-1.0, -0.5, -0.25);
  stripPoints->InsertNextPoint(-1.0, -0.5, -1.0);
  strip->SetPoints(stripPoints);
  vtkNew<vtkIdList> stripVerts;
  for (vtkIdType id : { 3, 0, 4, 1, 5, 2 })
  {
    stripVerts->InsertNextId(id);
  }
  strip->InsertNextCell(VTK_TRIANGLE_STRIP, stripVerts);

  vtkNew<vtkAxisAlignedReflectionFilter> stripReflectionFilter;
  stripReflectionFilter->SetInputData(strip);
  stripReflectionFilter->SetCopyInput(true);
  stripReflectionFilter->SetReflectAllInputArrays(true);
  stripReflectionFilter->SetPlaneModeToXMin();
  stripReflectionFilter->Update();
  auto stripOutput =
    vtkPartitionedDataSetCollection::SafeDownCast(stripReflectionFilter->GetOutput());
  AssertMacro(stripOutput->GetNumberOfPartitionedDataSets() == 2, "strip number of datasets");
  AssertMacro(stripOutput->GetNumberOfPoints() == 12, "strip number of points");
  AssertMacro(stripOutput->GetNumberOfCells() == 2, "Expected 2 triangle strips");

  // The reflected strip
  vtkUnstructuredGrid* reflectedStrip = GetReflection(stripReflectionFilter);
  const std::array<std::array<double, 3>, 6> stripExpectedPoints = { { { -2.0, 0.0, -0.25 },
    { -1.0, 0.0, -0.25 }, { -1.0, 0.0, -1.0 }, { -2.0, -0.5, -0.25 }, { -1.0, -0.5, -0.25 },
    { -1.0, -0.5, -1.0 } } };
  for (vtkIdType i = 0; i < 6; i++)
  {
    reflectedStrip->GetPoint(i, pt);
    AssertMacro(pt[0] == stripExpectedPoints[i][0] && pt[1] == stripExpectedPoints[i][1] &&
        pt[2] == stripExpectedPoints[i][2],
      "strip point mismatch");
  }
  reflectedStrip->GetCellPoints(0, cellPtIds);
  AssertMacro(cellPtIds->GetNumberOfIds() == 7, "Expected 7 ids for triangle strip");
  std::array<vtkIdType, 7> stripExpectedIds = { { 3, 4, 0, 4, 1, 5, 2 } };
  for (vtkIdType i = 0; i < cellPtIds->GetNumberOfIds(); ++i)
  {
    AssertMacro(cellPtIds->GetId(i) == stripExpectedIds[i], "Cell point id mismatch");
  }

  return EXIT_SUCCESS;
}
