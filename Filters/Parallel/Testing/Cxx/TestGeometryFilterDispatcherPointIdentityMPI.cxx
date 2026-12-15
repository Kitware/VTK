// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * With PreserveOriginalPointIds, a rank whose partition has nonlinear cells
 * recomputes its geometry on every update, and recomputing communicates. A rank
 * with only linear cells must recompute too, or an attribute-only update hangs.
 */
#include "vtkDataSetAttributes.h"
#include "vtkDoubleArray.h"
#include "vtkGeometryFilterDispatcher.h"
#include "vtkIdTypeArray.h"
#include "vtkInformation.h"
#include "vtkInformationStringKey.h"
#include "vtkLogger.h"
#include "vtkMPIController.h"
#include "vtkMultiBlockDataSet.h"
#include "vtkNew.h"
#include "vtkPointData.h"
#include "vtkPoints.h"
#include "vtkPolyData.h"
#include "vtkSmartPointer.h"
#include "vtkUnstructuredGrid.h"

#include <cstdlib>

namespace
{
// Rank 0 has a biquadratic quad, which is subdivided. The other ranks have a
// linear triangle.
vtkSmartPointer<vtkUnstructuredGrid> MakePartition(int rank, vtkDoubleArray* scalars)
{
  auto grid = vtkSmartPointer<vtkUnstructuredGrid>::New();
  vtkNew<vtkPoints> points;
  if (rank == 0)
  {
    const double coordinates[9][3] = { { 0, 0, 0 }, { 2, 0, 0 }, { 2, 2, 0 }, { 0, 2, 0 },
      { 1, 0, 0 }, { 2, 1, 0 }, { 1, 2, 0 }, { 0, 1, 0 }, { 1, 1, 0 } };
    for (const auto& point : coordinates)
    {
      points->InsertNextPoint(point);
    }
    const vtkIdType biquadratic[9] = { 0, 1, 2, 3, 4, 5, 6, 7, 8 };
    grid->InsertNextCell(VTK_BIQUADRATIC_QUAD, 9, biquadratic);
  }
  else
  {
    points->InsertNextPoint(3, 0, 0);
    points->InsertNextPoint(4, 0, 0);
    points->InsertNextPoint(3, 1, 0);
    const vtkIdType triangle[3] = { 0, 1, 2 };
    grid->InsertNextCell(VTK_TRIANGLE, 3, triangle);
  }
  grid->SetPoints(points);
  scalars->SetName("scalars");
  scalars->SetNumberOfValues(points->GetNumberOfPoints());
  scalars->Fill(1.0);
  grid->GetPointData()->AddArray(scalars);
  return grid;
}

bool HasPointIdentity(vtkPolyData* output)
{
  auto* flags = output->GetPointData()->GetAttribute(vtkDataSetAttributes::EDGEFLAG);
  const char* name = flags
    ? flags->GetInformation()->Get(vtkDataSetAttributes::EDGEFLAG_ORIGINAL_POINT_IDS())
    : nullptr;
  auto* identity =
    name ? vtkIdTypeArray::SafeDownCast(output->GetPointData()->GetArray(name)) : nullptr;
  return identity && identity->GetNumberOfValues() == output->GetNumberOfPoints() &&
    identity->GetValue(0) == 0;
}
}

int TestGeometryFilterDispatcherPointIdentityMPI(int argc, char* argv[])
{
  vtkNew<vtkMPIController> controller;
  controller->Initialize(&argc, &argv);
  vtkMultiProcessController::SetGlobalController(controller);
  const int rank = controller->GetLocalProcessId();

  vtkNew<vtkDoubleArray> scalars;
  vtkNew<vtkMultiBlockDataSet> blocks;
  blocks->SetBlock(0, MakePartition(rank, scalars));

  vtkNew<vtkGeometryFilterDispatcher> dispatcher;
  dispatcher->SetController(controller);
  dispatcher->UseOutlineOff();
  dispatcher->SetNonlinearSubdivisionLevel(2);
  dispatcher->PreserveOriginalPointIdsOn();
  dispatcher->SetInputData(blocks);
  dispatcher->Update();

  // Change only the attributes: every rank must agree on recomputing.
  scalars->Fill(2.0);
  blocks->Modified();
  dispatcher->Update();

  int ok = 1;
  auto* output = vtkMultiBlockDataSet::SafeDownCast(dispatcher->GetOutputDataObject(0));
  auto* block = output ? vtkPolyData::SafeDownCast(output->GetBlock(0)) : nullptr;
  auto* updated =
    block ? vtkDoubleArray::SafeDownCast(block->GetPointData()->GetArray("scalars")) : nullptr;
  if (!updated || updated->GetNumberOfValues() == 0 || updated->GetValue(0) != 2.0)
  {
    vtkLog(ERROR, "Rank " << rank << ": the attribute-only update is missing.");
    ok = 0;
  }
  else if (rank == 0 && !HasPointIdentity(block))
  {
    vtkLog(ERROR, "Rank 0: missing edge flags or point identity.");
    ok = 0;
  }

  int allOk = 0;
  controller->AllReduce(&ok, &allOk, 1, vtkCommunicator::MIN_OP);
  vtkMultiProcessController::SetGlobalController(nullptr);
  controller->Finalize();
  return allOk ? EXIT_SUCCESS : EXIT_FAILURE;
}
