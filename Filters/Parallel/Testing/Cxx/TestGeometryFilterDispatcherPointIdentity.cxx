// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * With PreserveOriginalPointIds, the recovered edge flags of subdivided
 * nonlinear cells name a point identity array. Attribute-only updates must keep
 * both, even when an input array, or an array of another block, has the same
 * name. Without the option, identities from the input are passed through as on
 * any other update.
 */
#include "vtkCellArray.h"
#include "vtkCellData.h"
#include "vtkDataSetAttributes.h"
#include "vtkDoubleArray.h"
#include "vtkGeometryFilterDispatcher.h"
#include "vtkIdTypeArray.h"
#include "vtkInformation.h"
#include "vtkInformationStringKey.h"
#include "vtkLogger.h"
#include "vtkMultiBlockDataSet.h"
#include "vtkNew.h"
#include "vtkPointData.h"
#include "vtkPoints.h"
#include "vtkPolyData.h"
#include "vtkSmartPointer.h"
#include "vtkUnsignedCharArray.h"
#include "vtkUnstructuredGrid.h"

#include <cstdlib>

namespace
{
const char* const IdentityName = "vtkGeometryWireframePointIds";

vtkIdTypeArray* GetPointIdentity(const char* what, vtkDataObject* object)
{
  auto* output = vtkPolyData::SafeDownCast(object);
  if (!output)
  {
    vtkLog(ERROR, << what << ": output is not polydata.");
    return nullptr;
  }
  auto* flags = output->GetPointData()->GetAttribute(vtkDataSetAttributes::EDGEFLAG);
  const char* name = flags
    ? flags->GetInformation()->Get(vtkDataSetAttributes::EDGEFLAG_ORIGINAL_POINT_IDS())
    : nullptr;
  auto* identity =
    name ? vtkIdTypeArray::SafeDownCast(output->GetPointData()->GetArray(name)) : nullptr;
  if (!identity || identity->GetNumberOfValues() != output->GetNumberOfPoints())
  {
    vtkLog(ERROR, << what << ": missing edge flags or point identity.");
    return nullptr;
  }
  return identity;
}

// The identity maps output points to input points, so the first is point 0.
// Subdivision adds edges, which the recovered edge flags hide.
bool HasPointIdentity(const char* what, vtkDataObject* object)
{
  auto* identity = GetPointIdentity(what, object);
  if (identity && identity->GetValue(0) != 0)
  {
    vtkLog(ERROR, << what << ": point identity holds another array's values.");
    return false;
  }
  auto* flags = identity ? vtkPolyData::SafeDownCast(object)->GetPointData()->GetAttribute(
                             vtkDataSetAttributes::EDGEFLAG)
                         : nullptr;
  if (flags && flags->GetRange(0)[0] != 0)
  {
    vtkLog(ERROR, << what << ": edge flags hide no subdivision edge.");
    return false;
  }
  return identity != nullptr;
}

vtkSmartPointer<vtkUnstructuredGrid> MakeBiquadraticQuad()
{
  vtkNew<vtkPoints> points;
  const double coordinates[9][3] = { { 0, 0, 0 }, { 2, 0, 0 }, { 2, 2, 0 }, { 0, 2, 0 },
    { 1, 0, 0 }, { 2, 1, 0 }, { 1, 2, 0 }, { 0, 1, 0 }, { 1, 1, 0 } };
  for (const auto& point : coordinates)
  {
    points->InsertNextPoint(point);
  }
  auto grid = vtkSmartPointer<vtkUnstructuredGrid>::New();
  grid->SetPoints(points);
  const vtkIdType biquadratic[9] = { 0, 1, 2, 3, 4, 5, 6, 7, 8 };
  grid->InsertNextCell(VTK_BIQUADRATIC_QUAD, 9, biquadratic);
  return grid;
}

void Subdivide(vtkGeometryFilterDispatcher* dispatcher, vtkDataObject* input)
{
  dispatcher->UseOutlineOff();
  dispatcher->SetNonlinearSubdivisionLevel(2);
  dispatcher->PreserveOriginalPointIdsOn();
  dispatcher->SetInputData(input);
  dispatcher->Update();
}

bool KeepsOtherBlocks()
{
  // One block has the point identity. Another has an array of that name, which
  // the cache must not keep once the input drops it.
  vtkNew<vtkPolyData> polyData;
  vtkNew<vtkPoints> points;
  points->InsertNextPoint(0, 0, 0);
  polyData->SetPoints(points);
  vtkNew<vtkIdTypeArray> clash;
  clash->SetName(IdentityName);
  clash->InsertNextValue(42);
  polyData->GetPointData()->AddArray(clash);
  vtkNew<vtkMultiBlockDataSet> blocks;
  blocks->SetBlock(0, MakeBiquadraticQuad());
  blocks->SetBlock(1, polyData);
  vtkNew<vtkGeometryFilterDispatcher> dispatcher;
  Subdivide(dispatcher, blocks);
  polyData->GetPointData()->RemoveArray(IdentityName);
  blocks->Modified();
  dispatcher->Update();
  auto* output = vtkMultiBlockDataSet::SafeDownCast(dispatcher->GetOutputDataObject(0));
  auto* other = output ? vtkPolyData::SafeDownCast(output->GetBlock(1)) : nullptr;
  if (!other || other->GetPointData()->GetArray(IdentityName))
  {
    vtkLog(ERROR, "Removed array of another block: still in the output.");
    return false;
  }
  return HasPointIdentity("Block with the point identity", output->GetBlock(0));
}

bool PassesInputIdentity()
{
  // A triangle whose edge flags name an identity array from upstream.
  vtkNew<vtkPoints> points;
  points->InsertNextPoint(0, 0, 0);
  points->InsertNextPoint(1, 0, 0);
  points->InsertNextPoint(0, 1, 0);
  vtkNew<vtkPolyData> polyData;
  polyData->SetPoints(points);
  vtkNew<vtkCellArray> polys;
  const vtkIdType triangle[3] = { 0, 1, 2 };
  polys->InsertNextCell(3, triangle);
  polyData->SetPolys(polys);
  vtkNew<vtkIdTypeArray> upstream;
  upstream->SetName("upstreamIds");
  for (vtkIdType i = 0; i < 3; ++i)
  {
    upstream->InsertNextValue(i);
  }
  vtkNew<vtkUnsignedCharArray> flags;
  flags->SetName("flags");
  for (vtkIdType i = 0; i < 3; ++i)
  {
    flags->InsertNextValue(1);
  }
  flags->GetInformation()->Set(vtkDataSetAttributes::EDGEFLAG_ORIGINAL_POINT_IDS(), "upstreamIds");
  polyData->GetPointData()->AddArray(upstream);
  polyData->GetPointData()->AddArray(flags);
  polyData->GetPointData()->SetActiveAttribute("flags", vtkDataSetAttributes::EDGEFLAG);

  vtkNew<vtkGeometryFilterDispatcher> dispatcher;
  dispatcher->UseOutlineOff();
  dispatcher->SetInputData(polyData);
  dispatcher->Update();
  polyData->GetPointData()->RemoveArray("upstreamIds");
  flags->GetInformation()->Remove(vtkDataSetAttributes::EDGEFLAG_ORIGINAL_POINT_IDS());
  dispatcher->Update();
  auto* output = vtkPolyData::SafeDownCast(dispatcher->GetOutput());
  if (!output || output->GetPointData()->GetArray("upstreamIds"))
  {
    vtkLog(ERROR, "Removed input identity: still in the output.");
    return false;
  }
  return true;
}
}

int TestGeometryFilterDispatcherPointIdentity(int, char*[])
{
  bool ok = KeepsOtherBlocks();
  ok &= PassesInputIdentity();

  auto grid = MakeBiquadraticQuad();
  vtkNew<vtkGeometryFilterDispatcher> gridDispatcher;
  Subdivide(gridDispatcher, grid);
  ok &= HasPointIdentity("Subdivided grid", gridDispatcher->GetOutput());

  // Only attributes change.
  vtkNew<vtkDoubleArray> values;
  values->SetName("values");
  values->SetNumberOfValues(grid->GetNumberOfPoints());
  values->FillValue(1);
  grid->GetPointData()->AddArray(values);
  gridDispatcher->Update();
  ok &= HasPointIdentity("Attribute-only update", gridDispatcher->GetOutput());
  auto* updated = vtkPolyData::SafeDownCast(gridDispatcher->GetOutput());
  if (!updated || !updated->GetPointData()->GetArray("values"))
  {
    vtkLog(ERROR, "Attribute-only update: missing the new input array.");
    ok = false;
  }

  // Input arrays named like the recovered arrays must not replace them.
  vtkNew<vtkUnsignedCharArray> flagClash;
  flagClash->SetName("vtkEdgeFlags");
  flagClash->SetNumberOfValues(grid->GetNumberOfPoints());
  flagClash->FillValue(1);
  grid->GetPointData()->AddArray(flagClash);
  gridDispatcher->Update();
  ok &= HasPointIdentity("Input array with the edge flag name", gridDispatcher->GetOutput());
  grid->GetPointData()->RemoveArray("vtkEdgeFlags");
  vtkNew<vtkIdTypeArray> pointClash;
  pointClash->SetName(IdentityName);
  pointClash->SetNumberOfValues(grid->GetNumberOfPoints());
  pointClash->FillValue(42);
  grid->GetPointData()->AddArray(pointClash);
  gridDispatcher->Update();
  ok &= HasPointIdentity("Input point array with the identity name", gridDispatcher->GetOutput());
  grid->GetPointData()->RemoveArray(IdentityName);

  // A cell array with that name must not outlive its removal from the input.
  vtkNew<vtkIdTypeArray> cellClash;
  cellClash->SetName(IdentityName);
  cellClash->SetNumberOfValues(grid->GetNumberOfCells());
  cellClash->FillValue(42);
  grid->GetCellData()->AddArray(cellClash);
  gridDispatcher->Update();
  ok &= HasPointIdentity("Input cell array with the identity name", gridDispatcher->GetOutput());
  grid->GetCellData()->RemoveArray(IdentityName);
  gridDispatcher->Update();
  auto* removed = vtkPolyData::SafeDownCast(gridDispatcher->GetOutput());
  if (!removed || removed->GetCellData()->GetArray(IdentityName))
  {
    vtkLog(ERROR, "Removed input cell array: still in the output.");
    ok = false;
  }
  ok &= HasPointIdentity("Removed input cell array", gridDispatcher->GetOutput());
  return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}
