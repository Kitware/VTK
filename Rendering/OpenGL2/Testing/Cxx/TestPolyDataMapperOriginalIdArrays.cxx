// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
// The polydata mapper's selection code reads id arrays that are not a vtkIdTypeArray:
// the original ids vtkGeometryFilterDispatcher gives are implicit arrays for a polydata
// passed through, and vtkAOSDataArrayTemplate<vtkIdType> once a filter copies them.

#include "vtkAOSDataArrayTemplate.h"
#include "vtkActor.h"
#include "vtkAffineArray.h"
#include "vtkCellData.h"
#include "vtkDataObject.h"
#include "vtkHardwareSelector.h"
#include "vtkIdTypeArray.h"
#include "vtkNew.h"
#include "vtkObjectFactory.h"
#include "vtkOpenGLPolyDataMapper.h"
#include "vtkPlaneSource.h"
#include "vtkPolyData.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkSelection.h"
#include "vtkSelectionNode.h"
#include "vtkSmartPointer.h"

#include <cstdlib>
#include <iostream>
#include <tuple>
#include <vector>

namespace
{
// Gives the test the mapper's selection cache, which renders a selection by index.
class SelectionCacheMapper : public vtkOpenGLPolyDataMapper
{
public:
  static SelectionCacheMapper* New();
  vtkTypeMacro(SelectionCacheMapper, vtkOpenGLPolyDataMapper);

  // The cells whose id in arrayName is id.
  std::vector<vtkIdType> CellsWithId(const char* arrayName, vtkPolyData* poly, vtkIdType id)
  {
    this->BuildSelectionCache(arrayName, false, poly);
    auto found = this->SelectionCache.find(std::make_tuple(0U, 0U, id));
    return found == this->SelectionCache.end() ? std::vector<vtkIdType>() : found->second;
  }
};
vtkStandardNewMacro(SelectionCacheMapper);

// The cell ids a hardware selection of the whole window reports.
std::vector<vtkIdType> SelectCells(vtkRenderer* renderer)
{
  vtkNew<vtkHardwareSelector> selector;
  selector->SetRenderer(renderer);
  selector->SetFieldAssociation(vtkDataObject::FIELD_ASSOCIATION_CELLS);
  const int* size = renderer->GetRenderWindow()->GetSize();
  selector->SetArea(0, 0, size[0] - 1, size[1] - 1);
  vtkSmartPointer<vtkSelection> selection = vtk::TakeSmartPointer(selector->Select());
  std::vector<vtkIdType> ids;
  vtkSelectionNode* node = selection ? selection->GetNode(0) : nullptr;
  vtkIdTypeArray* list = node ? vtkIdTypeArray::SafeDownCast(node->GetSelectionList()) : nullptr;
  for (vtkIdType i = 0; list && i < list->GetNumberOfTuples(); ++i)
  {
    ids.push_back(list->GetValue(i));
  }
  return ids;
}
}

//------------------------------------------------------------------------------
int TestPolyDataMapperOriginalIdArrays(int vtkNotUsed(argc), char* vtkNotUsed(argv)[])
{
  vtkNew<vtkPlaneSource> plane;
  plane->SetResolution(4, 4);
  plane->Update();
  vtkNew<vtkPolyData> poly;
  poly->ShallowCopy(plane->GetOutput());
  const vtkIdType numberOfCells = poly->GetNumberOfCells();

  // Ids 0, 1, 2, ..., as the dispatcher gives a polydata passed through.
  vtkNew<vtkAffineArray<vtkIdType>> identityIds;
  identityIds->ConstructBackend(1, 0);
  identityIds->SetNumberOfTuples(numberOfCells);
  identityIds->SetName("identityIds");
  poly->GetCellData()->AddArray(identityIds);

  // Ids 100, 101, ..., implicit.
  vtkNew<vtkAffineArray<vtkIdType>> implicitIds;
  implicitIds->ConstructBackend(1, 100);
  implicitIds->SetNumberOfTuples(numberOfCells);
  implicitIds->SetName("implicitIds");
  poly->GetCellData()->AddArray(implicitIds);

  // Ids 200, 201, ..., in the array type a filter copying an implicit array makes.
  vtkDataArray* implicitBase = implicitIds;
  vtkSmartPointer<vtkDataArray> copiedIds = vtk::TakeSmartPointer(implicitBase->NewInstance());
  if (vtkIdTypeArray::SafeDownCast(copiedIds) ||
    !vtkAOSDataArrayTemplate<vtkIdType>::SafeDownCast(copiedIds))
  {
    std::cerr << "A copy of an implicit id array should be a vtkAOSDataArrayTemplate<vtkIdType>, "
                 "not a vtkIdTypeArray, got "
              << copiedIds->GetClassName() << "\n";
    return EXIT_FAILURE;
  }
  copiedIds->SetNumberOfTuples(numberOfCells);
  for (vtkIdType i = 0; i < numberOfCells; ++i)
  {
    copiedIds->SetComponent(i, 0, static_cast<double>(200 + i));
  }
  copiedIds->SetName("copiedIds");
  poly->GetCellData()->AddArray(copiedIds);

  vtkNew<SelectionCacheMapper> mapper;
  mapper->SetInputData(poly);

  // A selection rendered by index finds each cell through either array.
  for (vtkIdType i = 0; i < numberOfCells; ++i)
  {
    const std::vector<vtkIdType> expected{ i };
    if (mapper->CellsWithId("implicitIds", poly, 100 + i) != expected ||
      mapper->CellsWithId("copiedIds", poly, 200 + i) != expected)
    {
      std::cerr << "The selection cache does not map id " << i << " back to its cell\n";
      return EXIT_FAILURE;
    }
  }

  vtkNew<vtkActor> actor;
  actor->SetMapper(mapper);
  vtkNew<vtkRenderer> renderer;
  renderer->AddActor(actor);
  vtkNew<vtkRenderWindow> window;
  window->SetOffScreenRendering(true);
  window->SetSize(300, 300);
  window->AddRenderer(renderer);
  renderer->ResetCamera();
  window->Render();

  // A hardware selection reports the ids of the copied array.
  mapper->SetCellIdArrayName("copiedIds");
  std::vector<vtkIdType> ids = SelectCells(renderer);
  if (static_cast<vtkIdType>(ids.size()) != numberOfCells)
  {
    std::cerr << "Selected " << ids.size() << " cells through copiedIds, expected " << numberOfCells
              << "\n";
    return EXIT_FAILURE;
  }
  for (vtkIdType id : ids)
  {
    if (id < 200 || id >= 200 + numberOfCells)
    {
      std::cerr << "Selected id " << id << " is not one of copiedIds\n";
      return EXIT_FAILURE;
    }
  }

  // And the rendered ids for the identity array.
  mapper->SetCellIdArrayName("identityIds");
  ids = SelectCells(renderer);
  if (static_cast<vtkIdType>(ids.size()) != numberOfCells)
  {
    std::cerr << "Selected " << ids.size() << " cells through identityIds, expected "
              << numberOfCells << "\n";
    return EXIT_FAILURE;
  }
  for (vtkIdType id : ids)
  {
    if (id < 0 || id >= numberOfCells)
    {
      std::cerr << "Selected id " << id << " is not a cell of the plane\n";
      return EXIT_FAILURE;
    }
  }

  return EXIT_SUCCESS;
}
