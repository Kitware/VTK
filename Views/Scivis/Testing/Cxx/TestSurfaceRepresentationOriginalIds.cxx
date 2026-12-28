// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
// The original ids vtkGeometryFilterDispatcher gives a polydata are implicit when it is
// passed through, written out when it is triangulated, and copied by feature edges.
// vtkSurfaceRepresentation maps a selection back to the input through each.

#include "ScivisTestUtilities.h"
#include "vtkAOSDataArrayTemplate.h"
#include "vtkActor.h"
#include "vtkAffineArray.h"
#include "vtkCellData.h"
#include "vtkCubeSource.h"
#include "vtkGeometryFilterDispatcher.h"
#include "vtkIdTypeArray.h"
#include "vtkInformation.h"
#include "vtkNew.h"
#include "vtkObjectFactory.h"
#include "vtkPointData.h"
#include "vtkPolyData.h"
#include "vtkRenderWindow.h"
#include "vtkScivisView.h"
#include "vtkSelection.h"
#include "vtkSelectionNode.h"
#include "vtkSmartPointer.h"
#include "vtkSurfaceRepresentation.h"

namespace
{
// Gives the test the representation's mapping of a selection to the input.
class ConvertingRepresentation : public vtkSurfaceRepresentation
{
public:
  static ConvertingRepresentation* New();
  vtkTypeMacro(ConvertingRepresentation, vtkSurfaceRepresentation);

  vtkSmartPointer<vtkSelection> Convert(vtkScivisView* view, vtkSelection* selection)
  {
    return vtk::TakeSmartPointer(this->ConvertSelection(view, selection));
  }
};
vtkStandardNewMacro(ConvertingRepresentation);

bool IsIdentity(vtkDataArray* ids)
{
  for (vtkIdType i = 0; i < ids->GetNumberOfTuples(); ++i)
  {
    if (static_cast<vtkIdType>(ids->GetComponent(i, 0)) != i)
    {
      return false;
    }
  }
  return true;
}

// The surface of the input rather than its outline, as the representation asks.
vtkPolyData* Update(vtkGeometryFilterDispatcher* filter)
{
  filter->SetUseOutline(false);
  filter->Update();
  return vtkPolyData::SafeDownCast(filter->GetOutputDataObject(0));
}
}

//------------------------------------------------------------------------------
int TestSurfaceRepresentationOriginalIds(int vtkNotUsed(argc), char* vtkNotUsed(argv)[])
{
  vtkNew<vtkCubeSource> cube;
  cube->Update();
  vtkPolyData* input = cube->GetOutput();
  const vtkIdType numberOfCells = input->GetNumberOfCells();

  // Passed through: implicit ids 0, 1, 2, ...
  {
    vtkNew<vtkGeometryFilterDispatcher> filter;
    filter->SetInputData(input);
    vtkPolyData* output = Update(filter);
    vtkDataArray* pointIds = output->GetPointData()->GetArray("vtkOriginalPointIds");
    vtkDataArray* cellIds = output->GetCellData()->GetArray("vtkOriginalCellIds");
    CHECK(vtkAffineArray<vtkIdType>::SafeDownCast(pointIds) &&
        vtkAffineArray<vtkIdType>::SafeDownCast(cellIds),
      "A polydata passed through should get implicit original ids, got "
        << (pointIds ? pointIds->GetClassName() : "none") << " and "
        << (cellIds ? cellIds->GetClassName() : "none"));
    CHECK(pointIds->GetNumberOfTuples() == input->GetNumberOfPoints() &&
        cellIds->GetNumberOfTuples() == numberOfCells,
      "The original ids should cover every point and cell");
    CHECK(IsIdentity(pointIds) && IsIdentity(cellIds),
      "The original ids of a polydata passed through should be 0, 1, 2, ...");
  }

  // Triangulated: written out, as filters downstream need.
  {
    vtkNew<vtkGeometryFilterDispatcher> filter;
    filter->SetInputData(input);
    filter->SetTriangulate(true);
    vtkPolyData* output = Update(filter);
    vtkIdTypeArray* pointIds =
      vtkIdTypeArray::SafeDownCast(output->GetPointData()->GetArray("vtkOriginalPointIds"));
    vtkIdTypeArray* cellIds =
      vtkIdTypeArray::SafeDownCast(output->GetCellData()->GetArray("vtkOriginalCellIds"));
    CHECK(pointIds && cellIds, "A triangulated polydata should get vtkIdTypeArray original ids");
    CHECK(cellIds->GetNumberOfTuples() == 2 * numberOfCells,
      "Each quad should give two triangles, got " << cellIds->GetNumberOfTuples());
    for (vtkIdType i = 0; i < cellIds->GetNumberOfTuples(); ++i)
    {
      CHECK(cellIds->GetValue(i) == i / 2,
        "Triangle " << i << " should come from quad " << i / 2 << ", got " << cellIds->GetValue(i));
    }
  }

  // Feature edges: the filter copies the implicit ids into a
  // vtkAOSDataArrayTemplate<vtkIdType>, and they are not 0, 1, 2, ... any more.
  {
    vtkNew<vtkGeometryFilterDispatcher> filter;
    filter->SetInputData(input);
    filter->SetGenerateFeatureEdges(true);
    vtkPolyData* output = Update(filter);
    vtkDataArray* cellIds = output->GetCellData()->GetArray("vtkOriginalCellIds");
    CHECK(vtkAOSDataArrayTemplate<vtkIdType>::SafeDownCast(cellIds) &&
        !vtkIdTypeArray::SafeDownCast(cellIds),
      "Feature edges should copy the original cell ids into a "
      "vtkAOSDataArrayTemplate<vtkIdType>, got "
        << (cellIds ? cellIds->GetClassName() : "none"));
    CHECK(output->GetNumberOfCells() > numberOfCells && !IsIdentity(cellIds),
      "The feature edges' original cell ids should not be 0, 1, 2, ...");
  }

  // The representation maps a selection of feature edges to the faces they came from.
  vtkNew<vtkScivisView> view;
  view->GetRenderWindow()->SetOffScreenRendering(true);
  view->SetWindowSize(300, 300);
  vtkNew<ConvertingRepresentation> rep;
  rep->SetInputConnection(cube->GetOutputPort());
  rep->SetRepresentationToFeatureEdges();
  view->AddRepresentation(rep);
  view->Render();

  vtkPolyData* surface =
    vtkPolyData::SafeDownCast(rep->GetGeometryFilter()->GetOutputDataObject(0));
  CHECK(surface, "The representation should have a surface");
  vtkDataArray* cellIds = surface->GetCellData()->GetArray("vtkOriginalCellIds");
  CHECK(cellIds && !vtkIdTypeArray::SafeDownCast(cellIds),
    "The representation's feature edges should have copied original cell ids");
  vtkIdType edge = 0;
  while (edge < cellIds->GetNumberOfTuples() &&
    static_cast<vtkIdType>(cellIds->GetComponent(edge, 0)) == edge)
  {
    ++edge;
  }
  CHECK(edge < cellIds->GetNumberOfTuples(), "Some edge should come from a face of another id");
  const auto face = static_cast<vtkIdType>(cellIds->GetComponent(edge, 0));

  vtkNew<vtkIdTypeArray> list;
  list->InsertNextValue(edge);
  vtkNew<vtkSelectionNode> node;
  node->SetContentType(vtkSelectionNode::INDICES);
  node->SetFieldType(vtkSelectionNode::CELL);
  node->SetSelectionList(list);
  // As a pick does: without a prop, the ids would be the input's already.
  node->GetProperties()->Set(vtkSelectionNode::PROP(), rep->GetActor());
  vtkNew<vtkSelection> selection;
  selection->AddNode(node);

  vtkSmartPointer<vtkSelection> converted = rep->Convert(view, selection);
  vtkSelectionNode* convertedNode =
    converted && converted->GetNumberOfNodes() == 1 ? converted->GetNode(0) : nullptr;
  vtkIdTypeArray* convertedList =
    convertedNode ? vtkIdTypeArray::SafeDownCast(convertedNode->GetSelectionList()) : nullptr;
  CHECK(convertedList && convertedList->GetNumberOfTuples() == 1,
    "Selecting one edge should select one cell of the input");
  CHECK(convertedList->GetValue(0) == face,
    "Edge " << edge << " should select face " << face << ", got " << convertedList->GetValue(0));

  return EXIT_SUCCESS;
}
