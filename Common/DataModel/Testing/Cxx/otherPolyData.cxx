// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

// .NAME
// .SECTION Description
// this program tests vtkPolyData

#include "vtkCellArray.h"
#include "vtkCellData.h"
#include "vtkDataSetAttributes.h"
#include "vtkIdList.h"
#include "vtkIdTypeArray.h"
#include "vtkLogger.h"
#include "vtkNew.h"
#include "vtkPointData.h"
#include "vtkPoints.h"
#include "vtkPolyData.h"
#include "vtkUnsignedCharArray.h"

#include <algorithm>

namespace
{
//------------------------------------------------------------------------------
bool TestSupportsGhostArray()
{
  vtkNew<vtkPolyData> pd;
  if (!pd->SupportsGhostArray(vtkDataObject::POINT) || !pd->SupportsGhostArray(vtkDataObject::CELL))
  {
    vtkLog(ERROR, "Unexpected results on SupportsGhostArray");
    return false;
  }
  return true;
}

//------------------------------------------------------------------------------
bool TestRemoveGhostCells()
{
  vtkNew<vtkPolyData> pd;
  pd->SetVerts(vtkNew<vtkCellArray>());
  pd->SetLines(vtkNew<vtkCellArray>());
  pd->SetPolys(vtkNew<vtkCellArray>());
  pd->SetStrips(vtkNew<vtkCellArray>());
  vtkNew<vtkPoints> points;
  vtkNew<vtkIdList> pointIds;
  vtkNew<vtkUnsignedCharArray> ghosts;
  vtkNew<vtkIdTypeArray> ids;

  ghosts->SetName(vtkDataSetAttributes::GhostArrayName());
  ids->SetName("Ids");

  double p[3] = { 0.0, 0.0, 0.0 };
  points->SetNumberOfPoints(5);
  points->SetPoint(0, p);
  p[0] = -1.0;
  points->SetPoint(1, p);
  p[0] = 1.0;
  points->SetPoint(2, p);
  p[1] = 1.0;
  points->SetPoint(3, p);
  p[2] = 1.0;
  points->SetPoint(4, p);

  pd->SetPoints(points);

  pointIds->SetNumberOfIds(1);
  pointIds->SetId(0, 0);
  ghosts->InsertNextValue(vtkDataSetAttributes::DUPLICATECELL);
  pd->InsertNextCell(VTK_VERTEX, pointIds);
  pointIds->SetId(0, 1);
  ghosts->InsertNextValue(0);
  pd->InsertNextCell(VTK_VERTEX, pointIds);

  pointIds->SetNumberOfIds(2);
  pointIds->SetId(0, 3);
  pointIds->SetId(1, 1);
  ghosts->InsertNextValue(0);
  pd->InsertNextCell(VTK_LINE, pointIds);
  pointIds->SetId(1, 2);
  ghosts->InsertNextValue(vtkDataSetAttributes::DUPLICATECELL);
  pd->InsertNextCell(VTK_LINE, pointIds);

  pointIds->SetNumberOfIds(3);
  pointIds->SetId(0, 4);
  pointIds->SetId(1, 1);
  pointIds->SetId(2, 2);
  ghosts->InsertNextValue(vtkDataSetAttributes::DUPLICATECELL);
  pd->InsertNextCell(VTK_TRIANGLE, pointIds);
  pointIds->SetId(2, 3);
  ghosts->InsertNextValue(0);
  pd->InsertNextCell(VTK_TRIANGLE, pointIds);

  pointIds->SetNumberOfIds(3);
  pointIds->SetId(0, 1);
  pointIds->SetId(1, 2);
  pointIds->SetId(2, 3);
  ghosts->InsertNextValue(0);
  pd->InsertNextCell(VTK_TRIANGLE_STRIP, pointIds);
  pointIds->SetId(2, 4);
  ghosts->InsertNextValue(0);
  pd->InsertNextCell(VTK_TRIANGLE_STRIP, pointIds);
  pointIds->SetId(1, 3);
  ghosts->InsertNextValue(vtkDataSetAttributes::DUPLICATECELL);
  pd->InsertNextCell(VTK_TRIANGLE_STRIP, pointIds);

  pd->GetCellData()->AddArray(ghosts);

  ids->SetNumberOfValues(ghosts->GetNumberOfValues());
  for (vtkIdType cellId = 0; cellId < ids->GetNumberOfValues(); ++cellId)
  {
    ids->SetValue(cellId, cellId);
  }

  pd->GetCellData()->AddArray(ids);

  // ghosts: 1 0 0 1 1 0 0 0
  // ids:    0 1 2 3 4 5 6 7

  // Add dummy point data and field data
  vtkNew<vtkIdTypeArray> pointDataIds;
  pointDataIds->SetName("pointDataIds");
  for (vtkIdType pointId = 0; pointId < pd->GetNumberOfPoints(); ++pointId)
  {
    pointDataIds->InsertNextValue(pointId);
  }
  pd->GetPointData()->AddArray(pointDataIds);

  vtkNew<vtkIdTypeArray> field;
  field->SetName("field");
  field->InsertNextValue(17);
  pd->GetFieldData()->AddArray(field);

  pd->RemoveGhostCells();

  constexpr int nVerts = 1, nLines = 1, nPolys = 1, nStrips = 2;

  if (pd->GetNumberOfVerts() != nVerts || pd->GetNumberOfLines() != nLines ||
    pd->GetNumberOfPolys() != nPolys || pd->GetNumberOfStrips() != nStrips)
  {
    vtkLog(ERROR, "Removing ghosts failed... Wrong number of cells.");
    vtkLog(INFO, << pd->GetNumberOfVerts() << ", " << pd->GetNumberOfLines() << ", "
                 << pd->GetNumberOfPolys() << ", " << pd->GetNumberOfStrips());
    return false;
  }

  vtkIdTypeArray* newIds =
    vtkArrayDownCast<vtkIdTypeArray>(pd->GetCellData()->GetAbstractArray(ids->GetName()));

  if (newIds->GetValue(0) != 1 || newIds->GetValue(1) != 2 || newIds->GetValue(2) != 5 ||
    newIds->GetValue(3) != 6 || newIds->GetValue(4) != 7)
  {
    vtkLog(ERROR, "Removing ghosts failed... Wrong cell mapping.");
    return false;
  }

  // The first point should have been removed.
  if (pd->GetNumberOfPoints() != 4)
  {
    vtkLog(ERROR, "Removing ghosts fails... Wrong number of points.");
    return false;
  }

  // Check point data is still present and of the expected size
  vtkAbstractArray* ptArray = pd->GetPointData()->GetAbstractArray(pointDataIds->GetName());
  if (!ptArray || ptArray->GetNumberOfValues() != 4)
  {
    vtkLog(ERROR, "Removing ghosts failed... Unexpected point data content.");
    return false;
  }
  vtkIdTypeArray* fArray =
    vtkArrayDownCast<vtkIdTypeArray>(pd->GetFieldData()->GetAbstractArray(field->GetName()));
  if (!fArray || fArray->GetNumberOfValues() != 1 || fArray->GetValue(0) != 17)
  {
    vtkLog(ERROR, "Removing ghosts failed... Unexpected field data content.");
    return false;
  }

  return true;
}

//------------------------------------------------------------------------------
// Make pd a single triangle with its right angle at (x0, y0, 0) and unit legs
// along +x and +y.
void SetToTriangle(vtkPolyData* pd, double x0, double y0)
{
  vtkNew<vtkPoints> points;
  points->InsertNextPoint(x0, y0, 0.0);
  points->InsertNextPoint(x0 + 1.0, y0, 0.0);
  points->InsertNextPoint(x0, y0 + 1.0, 0.0);

  vtkNew<vtkCellArray> polys;
  const vtkIdType triangle[3] = { 0, 1, 2 };
  polys->InsertNextCell(3, triangle);

  pd->SetPoints(points);
  pd->SetPolys(polys);
}

//------------------------------------------------------------------------------
bool TestShallowCopyCellsBoundsUncachedSource()
{
  vtkNew<vtkPolyData> source;
  SetToTriangle(source, 0.0, 0.0);
  double bounds[6];

  // Built after the source, so the bounds cached here are newer than the
  // source's points and cells.
  vtkNew<vtkPolyData> target;
  target->ShallowCopy(source);

  const double expected[6] = { 0.0, 1.0, 0.0, 1.0, 0.0, 0.0 };
  target->GetCellsBounds(bounds);
  if (!std::equal(bounds, bounds + 6, expected))
  {
    vtkLog(ERROR, << "ShallowCopy from a source with uncached cell bounds gave cell bounds ("
                  << bounds[0] << ", " << bounds[1] << ", " << bounds[2] << ", " << bounds[3]
                  << ", " << bounds[4] << ", " << bounds[5] << "), expected (0, 1, 0, 1, 0, 0).");
    return false;
  }
  return true;
}

//------------------------------------------------------------------------------
bool TestShallowCopyCellsBoundsCachedSource()
{
  vtkNew<vtkPolyData> source;
  SetToTriangle(source, 0.0, 0.0);
  double bounds[6];

  // Built after the source, so the bounds cached here are newer than the
  // source's points and cells.
  vtkNew<vtkPolyData> target;
  SetToTriangle(target, 10.0, 10.0);
  target->ShallowCopy(source);

  const double expected[6] = { 0.0, 1.0, 0.0, 1.0, 0.0, 0.0 };
  target->GetCellsBounds(bounds);
  if (!std::equal(bounds, bounds + 6, expected))
  {
    vtkLog(ERROR, << "ShallowCopy from a source with cached cell bounds gave cell bounds ("
                  << bounds[0] << ", " << bounds[1] << ", " << bounds[2] << ", " << bounds[3]
                  << ", " << bounds[4] << ", " << bounds[5] << "), expected (0, 1, 0, 1, 0, 0).");
    return false;
  }
  return true;
}

} // anonymous namespace

//------------------------------------------------------------------------------
int otherPolyData(int, char*[])
{
  bool status = true;
  status &= TestSupportsGhostArray();
  status &= TestRemoveGhostCells();
  status &= TestShallowCopyCellsBoundsUncachedSource();
  status &= TestShallowCopyCellsBoundsCachedSource();
  return status ? EXIT_SUCCESS : EXIT_FAILURE;
}
