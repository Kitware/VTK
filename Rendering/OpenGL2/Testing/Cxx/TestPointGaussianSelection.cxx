// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "vtkRegressionTestImage.h"
#include "vtkTestUtilities.h"

#include "vtkActor.h"
#include "vtkCamera.h"
#include "vtkCellArray.h"
#include "vtkDataObject.h"
#include "vtkHardwareSelector.h"
#include "vtkIdTypeArray.h"
#include "vtkInformation.h"
#include "vtkLookupTable.h"
#include "vtkNew.h"
#include "vtkOpenGLPointGaussianMapper.h"
#include "vtkPointGaussianMapper.h"
#include "vtkPointSource.h"
#include "vtkPoints.h"
#include "vtkPolyData.h"
#include "vtkRandomAttributeGenerator.h"
#include "vtkRenderWindow.h"
#include "vtkRenderWindowInteractor.h"
#include "vtkRenderedAreaPicker.h"
#include "vtkRenderer.h"
#include "vtkSelection.h"
#include "vtkSelectionNode.h"
#include "vtkSmartPointer.h"

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <vector>

namespace
{
#define CHECK(condition)                                                                           \
  do                                                                                               \
  {                                                                                                \
    if (!(condition))                                                                              \
    {                                                                                              \
      std::cerr << "Line " << __LINE__ << ": check failed: " #condition << std::endl;              \
      return EXIT_FAILURE;                                                                         \
    }                                                                                              \
  } while (false)

/**
 * Pick individual splats with reordered and sparse vertex connectivity,
 * including polyvertex cells. Cell selection must return original cell IDs;
 * point selection must return original point IDs. Repeat after depth sorting
 * and camera reversal, reusing the window to keep one WebGL context.
 */
int TestCellSelection(vtkRenderWindow* window, bool instancing)
{
  constexpr vtkIdType sparseId = 65538;
  vtkNew<vtkPoints> points;
  points->SetNumberOfPoints(sparseId + 1);
  for (vtkIdType id = 0; id <= sparseId; ++id)
  {
    points->SetPoint(id, 0, 2, 0);
  }
  points->SetPoint(0, -0.6, 0, -0.2);
  points->SetPoint(2, 0, 0, 0.2);
  points->SetPoint(sparseId, 0.6, 0, 0);
  vtkNew<vtkPolyData> data;
  data->SetPoints(points);
  vtkNew<vtkOpenGLPointGaussianMapper> mapper;
  mapper->SetInputData(data);
  mapper->SetScaleFactor(0.08);
  mapper->SetUseInstancing(instancing);
  mapper->EmissiveOff();
  vtkNew<vtkActor> actor;
  actor->SetMapper(mapper);
  actor->ForceTranslucentOn();
  vtkNew<vtkRenderer> renderer;
  renderer->AddActor(actor);
  renderer->UseOITOff();
  window->AddRenderer(renderer);
  window->SetSize(201, 201);
  window->SetMultiSamples(0);
  auto* camera = renderer->GetActiveCamera();
  camera->ParallelProjectionOn();
  camera->SetParallelScale(1);
  camera->SetFocalPoint(0, 0, 0);
  camera->SetViewUp(0, 1, 0);

  const std::vector<std::vector<std::vector<vtkIdType>>> cases = {
    // Reordered connectivity: cell 0 references point 2, and cell 1 references point 0.
    { { 2 }, { 0 } },
    // Sparse connectivity: the two cells reference points 65538 and 2, skipping other points.
    { { sparseId }, { 2 } },
    // Polyvertex connectivity: points 2 and 0 belong to cell 0; point 65538 belongs to cell 1.
    { { 2, 0 }, { sparseId } }
  };
  for (const auto& cells : cases)
  {
    vtkNew<vtkCellArray> vertices;
    for (const auto& cell : cells)
    {
      vertices->InsertNextCell(static_cast<vtkIdType>(cell.size()), cell.data());
    }
    data->SetVerts(vertices);
    for (const bool sorting : { false, true })
    {
      mapper->SetUseDepthSorting(sorting);
      for (const int direction : { 1, -1 })
      {
        camera->SetPosition(0, 0, 4 * direction);
        renderer->ResetCameraClippingRange();
        for (const int association :
          { vtkDataObject::FIELD_ASSOCIATION_CELLS, vtkDataObject::FIELD_ASSOCIATION_POINTS })
        {
          // A normal render before selection may reorder point IDs. Selecting
          // cells must still address the original primitive-to-cell map.
          window->Render();
          for (size_t cellId = 0; cellId < cells.size(); ++cellId)
          {
            for (const auto pointId : cells[cellId])
            {
              double point[3];
              points->GetPoint(pointId, point);
              renderer->SetWorldPoint(point[0], point[1], point[2], 1);
              renderer->WorldToDisplay();
              const double* display = renderer->GetDisplayPoint();
              const int x = static_cast<int>(std::lround(display[0] - 0.5));
              const int y = static_cast<int>(std::lround(display[1] - 0.5));
              vtkNew<vtkHardwareSelector> selector;
              selector->SetRenderer(renderer);
              selector->SetFieldAssociation(association);
              selector->SetArea(x, y, x, y);
              vtkSmartPointer<vtkSelection> selection;
              selection.TakeReference(selector->Select());
              CHECK(selection);
              CHECK(selection->GetNumberOfNodes() == 1);
              auto* node = selection->GetNode(0);
              CHECK(node->GetProperties()->Get(vtkSelectionNode::PROP()) == actor.GetPointer());
              auto* ids = vtkIdTypeArray::SafeDownCast(node->GetSelectionList());
              CHECK(ids);
              CHECK(ids->GetNumberOfTuples() == 1);
              const vtkIdType expected = association == vtkDataObject::FIELD_ASSOCIATION_CELLS
                ? static_cast<vtkIdType>(cellId)
                : pointId;
              if (ids->GetValue(0) != expected)
              {
                std::cerr << "Selection mismatch: instancing=" << instancing
                          << ", sorting=" << sorting << ", direction=" << direction
                          << ", association=" << association << ", point=" << pointId
                          << ", cell=" << cellId << ", actual=" << ids->GetValue(0)
                          << ", expected=" << expected << '\n';
              }
              CHECK(ids->GetValue(0) == expected);
            }
          }
        }
      }
    }
  }
  window->RemoveRenderer(renderer);
  return EXIT_SUCCESS;
}
}

/**
 * Select splats in a screen rectangle and check the selected point IDs, actor,
 * and composite index, then compare the rendered image with its baseline.
 * The --instancing variant repeats these checks using instanced quads. Both
 * variants check cell and point IDs for reordered/sparse connectivity and
 * polyvertices, with and without depth sorting.
 */
int TestPointGaussianSelection(int argc, char* argv[])
{
  int desiredPoints = 1.0e3;

  vtkNew<vtkPointSource> points;
  points->SetNumberOfPoints(desiredPoints);
  points->SetRadius(pow(desiredPoints, 0.33) * 20.0);
  points->Update();

  vtkNew<vtkRandomAttributeGenerator> randomAttr;
  randomAttr->SetInputConnection(points->GetOutputPort());

  vtkNew<vtkPointGaussianMapper> mapper;
  for (int i = 1; i < argc; ++i)
  {
    if (std::strcmp(argv[i], "--instancing") == 0)
    {
      vtkOpenGLPointGaussianMapper::SafeDownCast(mapper)->UseInstancingOn();
    }
  }

  vtkNew<vtkRenderer> renderer;
  renderer->SetBackground(0.0, 0.0, 0.0);
  vtkNew<vtkRenderWindow> renderWindow;
  renderWindow->SetSize(300, 300);
  renderWindow->SetMultiSamples(0);
  renderWindow->AddRenderer(renderer);
  vtkNew<vtkRenderWindowInteractor> iren;
  iren->SetRenderWindow(renderWindow);

  vtkNew<vtkActor> actor;
  actor->SetMapper(mapper);
  renderer->AddActor(actor);

#ifdef TestPoints
  randomAttr->SetDataTypeToUnsignedChar();
  randomAttr->GeneratePointVectorsOn();
  randomAttr->SetMinimumComponentValue(0);
  randomAttr->SetMaximumComponentValue(255);
  randomAttr->Update();
  mapper->SetInputConnection(randomAttr->GetOutputPort());
  mapper->SelectColorArray("RandomPointVectors");
  mapper->SetScalarModeToUsePointFieldData();
  mapper->SetScaleFactor(0.0);
  mapper->EmissiveOff();
#else
  randomAttr->SetDataTypeToFloat();
  randomAttr->GeneratePointScalarsOn();
  randomAttr->GeneratePointVectorsOn();
  randomAttr->Update();

  mapper->SetInputConnection(randomAttr->GetOutputPort());
  mapper->SetColorModeToMapScalars();
  mapper->SetScalarModeToUsePointFieldData();
  mapper->SelectColorArray("RandomPointVectors");
  mapper->SetInterpolateScalarsBeforeMapping(0);
  mapper->SetScaleArray("RandomPointVectors");
  mapper->SetScaleArrayComponent(3);

  // Note that LookupTable is 4x faster than
  // ColorTransferFunction. So if you have a choice
  // Usa a lut instead.
  //
  vtkNew<vtkLookupTable> lut;
  lut->SetHueRange(0.1, 0.2);
  lut->SetSaturationRange(1.0, 0.5);
  lut->SetValueRange(0.8, 1.0);
  mapper->SetLookupTable(lut);
#endif

  renderWindow->Render();
  renderer->GetActiveCamera()->Zoom(3.5);
  renderWindow->Render();

  vtkNew<vtkHardwareSelector> selector;
  selector->SetFieldAssociation(vtkDataObject::FIELD_ASSOCIATION_POINTS);
  selector->SetRenderer(renderer);
  selector->SetArea(10, 10, 50, 50);
  vtkSelection* result = selector->Select();

  bool goodPick = false;

  if (result->GetNumberOfNodes() == 1)
  {
    vtkSelectionNode* node = result->GetNode(0);
    vtkIdTypeArray* selIds = vtkArrayDownCast<vtkIdTypeArray>(node->GetSelectionList());

    if (selIds)
    {
      vtkIdType numIds = selIds->GetNumberOfTuples();
      for (vtkIdType i = 0; i < numIds; ++i)
      {
        vtkIdType curId = selIds->GetValue(i);
        std::cerr << curId << "\n";
      }
    }

    if (node->GetProperties()->Has(vtkSelectionNode::PROP_ID()) &&
      node->GetProperties()->Get(vtkSelectionNode::PROP()) == actor.Get() &&
      node->GetProperties()->Get(vtkSelectionNode::COMPOSITE_INDEX()) == 1 && selIds &&
      selIds->GetNumberOfTuples() == 12 && selIds->GetValue(3) == 227)
    {
      goodPick = true;
    }
  }
  result->Delete();

  if (!goodPick)
  {
    std::cerr << "Incorrect splats picked!\n";
    return EXIT_FAILURE;
  }

  // Interact if desired
  int retVal = vtkRegressionTestImage(renderWindow);
  if (retVal == vtkRegressionTester::DO_INTERACTOR)
  {
    iren->Start();
  }

  if (retVal)
  {
    renderWindow->RemoveRenderer(renderer);
    return TestCellSelection(
      renderWindow, vtkOpenGLPointGaussianMapper::SafeDownCast(mapper)->GetUseInstancing());
  }
  return !retVal;
}
