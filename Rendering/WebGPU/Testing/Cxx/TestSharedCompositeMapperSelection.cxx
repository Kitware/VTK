// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "vtkActor.h"
#include "vtkCamera.h"
#include "vtkCellArray.h"
#include "vtkCellData.h"
#include "vtkCompositePolyDataMapper.h"
#include "vtkDataObject.h"
#include "vtkHardwareSelector.h"
#include "vtkIdTypeArray.h"
#include "vtkInformation.h"
#include "vtkLogger.h"
#include "vtkMultiBlockDataSet.h"
#include "vtkNew.h"
#include "vtkPoints.h"
#include "vtkPolyData.h"
#include "vtkProp.h"
#include "vtkProperty.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkSelection.h"
#include "vtkSelectionNode.h"
#include "vtkSmartPointer.h"
#include "vtkUnsignedIntArray.h"
#include "vtkWebGPURenderer.h"

#include <cstdlib>
#include <set>

namespace
{
constexpr int Width = 400;
constexpr int Height = 200;

bool CheckSelection(vtkRenderer* renderer, const std::set<vtkProp*>& expected)
{
  vtkNew<vtkHardwareSelector> selector;
  selector->SetRenderer(renderer);
  selector->SetFieldAssociation(vtkDataObject::FIELD_ASSOCIATION_POINTS);
  selector->SetArea(0, 0, Width - 1, Height - 1);
  if (!selector->CaptureBuffers())
  {
    return false;
  }
  // The surface depth pass must not report a point in the middle of either quad.
  for (const unsigned int x : { Width / 4, 3 * Width / 4 })
  {
    const unsigned int position[2] = { x, Height / 2 };
    if (selector->GetPixelInformation(position).Valid)
    {
      vtkLog(ERROR, "Point selection picked the interior of a triangle");
      return false;
    }
  }
  auto selection = vtk::TakeSmartPointer(selector->GenerateSelection());
  selector->ClearBuffers();
  if (!selection || selection->GetNumberOfNodes() != expected.size())
  {
    vtkLog(ERROR, "Point selection did not report every visible actor");
    return false;
  }
  std::set<vtkProp*> selectedProps;
  for (unsigned int i = 0; i < selection->GetNumberOfNodes(); ++i)
  {
    auto* node = selection->GetNode(i);
    auto* prop = vtkProp::SafeDownCast(node->GetProperties()->Get(vtkSelectionNode::PROP()));
    auto* ids = vtkArrayDownCast<vtkIdTypeArray>(node->GetSelectionList());
    std::set<vtkIdType> selectedIds;
    if (ids)
    {
      for (vtkIdType j = 0; j < ids->GetNumberOfValues(); ++j)
      {
        selectedIds.insert(ids->GetValue(j));
      }
    }
    if (expected.count(prop) != 1 || !selectedProps.insert(prop).second ||
      selectedIds != std::set<vtkIdType>{ 0, 1, 2, 3 })
    {
      vtkLog(ERROR, "Point selection changed the original prop or point IDs");
      return false;
    }
  }
  return true;
}

enum class Scenario
{
  SelectAfterFirstRender,
  SelectBeforeFirstRender,
  DifferentPointSizes,
  CompositeIds
};

bool CheckSharedMapper(bool useBundles, Scenario scenario)
{
  vtkNew<vtkPoints> points;
  points->InsertNextPoint(-0.6, -0.6, 0.0);
  points->InsertNextPoint(0.6, -0.6, 0.0);
  points->InsertNextPoint(0.6, 0.6, 0.0);
  points->InsertNextPoint(-0.6, 0.6, 0.0);
  vtkNew<vtkCellArray> cells;
  const vtkIdType first[3] = { 0, 1, 2 };
  const vtkIdType second[3] = { 0, 2, 3 };
  cells->InsertNextCell(3, first);
  cells->InsertNextCell(3, second);
  vtkNew<vtkPolyData> mesh;
  mesh->SetPoints(points);
  mesh->SetPolys(cells);
  vtkNew<vtkMultiBlockDataSet> blocks;
  blocks->SetBlock(0, mesh);
  vtkNew<vtkCompositePolyDataMapper> mapper;
  mapper->SetInputDataObject(blocks);
  vtkNew<vtkProperty> property;
  property->LightingOff();
  property->SetPointSize(7.0);
  vtkNew<vtkActor> left;
  vtkNew<vtkActor> right;
  for (auto* actor : { left.Get(), right.Get() })
  {
    actor->SetMapper(mapper);
    actor->SetProperty(property);
  }
  left->SetPosition(-1.0, 0.0, 0.0);
  right->SetPosition(1.0, 0.0, 0.0);
  vtkNew<vtkRenderer> baseRenderer;
  auto* renderer = vtkWebGPURenderer::SafeDownCast(baseRenderer);
  if (!renderer)
  {
    vtkLog(ERROR, "This test requires the WebGPU rendering backend");
    return false;
  }
  renderer->SetUseRenderBundles(useBundles);
  renderer->UseDeepFramebufferTransparencyOff();
  renderer->AddActor(left);
  renderer->AddActor(right);
  vtkNew<vtkRenderWindow> window;
  window->SetSize(Width, Height);
  window->SetMultiSamples(0);
  window->SetShowWindow(false);
  window->SetUseOffScreenBuffers(true);
  window->AddRenderer(renderer);
  auto* camera = renderer->GetActiveCamera();
  camera->SetPosition(0.0, 0.0, 10.0);
  camera->SetFocalPoint(0.0, 0.0, 0.0);
  camera->ParallelProjectionOn();
  camera->SetParallelScale(1.0);
  camera->SetClippingRange(1.0, 20.0);

  if (scenario == Scenario::CompositeIds)
  {
    vtkNew<vtkUnsignedIntArray> compositeIds;
    compositeIds->SetName("CompositeIds");
    compositeIds->InsertNextValue(17);
    compositeIds->InsertNextValue(19);
    mesh->GetCellData()->AddArray(compositeIds);
    mapper->SetCompositeIdArrayName(compositeIds->GetName());
    left->SetPosition(1.0, 0.0, 1.0);
    window->Render();
    left->PickableOff();

    // Pick through the front actor without an intervening display render.
    vtkNew<vtkHardwareSelector> selector;
    selector->SetRenderer(renderer);
    selector->SetFieldAssociation(vtkDataObject::FIELD_ASSOCIATION_CELLS);
    selector->SetArea(250, 50, 350, 150);
    if (!selector->CaptureBuffers())
    {
      return false;
    }
    const unsigned int positions[2][2] = { { 320, 80 }, { 280, 120 } };
    for (int i = 0; i < 2; ++i)
    {
      const auto hit = selector->GetPixelInformation(positions[i]);
      if (!hit.Valid || hit.Prop != right.Get() || hit.AttributeID != i ||
        hit.CompositeID != compositeIds->GetValue(i))
      {
        vtkLog(ERROR, "Cell selection lost the pickable actor, local cell id or composite id");
        return false;
      }
    }

    // The second triangle draws the shared corners (0 and 2) last.
    selector->ClearBuffers();
    selector->SetFieldAssociation(vtkDataObject::FIELD_ASSOCIATION_POINTS);
    selector->SetArea(230, 30, 370, 170);
    if (!selector->CaptureBuffers())
    {
      return false;
    }
    const unsigned int corners[4][2] = { { 240, 40 }, { 360, 40 }, { 360, 160 }, { 240, 160 } };
    const int cellIds[4] = { 1, 0, 1, 1 };
    for (int i = 0; i < 4; ++i)
    {
      const auto hit = selector->GetPixelInformation(corners[i]);
      if (!hit.Valid || hit.Prop != right.Get() || hit.AttributeID != i ||
        hit.CompositeID != compositeIds->GetValue(cellIds[i]) || hit.ProcessID != 0)
      {
        vtkLog(ERROR,
          "Point " << hit.AttributeID << " returned composite id " << hit.CompositeID
                   << " and process id " << hit.ProcessID);
        return false;
      }
    }
    return true;
  }

  if (scenario == Scenario::DifferentPointSizes)
  {
    // The actors need different point pipelines. The wide one builds its selection
    // pipelines alone, then the narrow one draws a surface alone. When both are
    // selected, the narrow actor synchronizes the delegate first and the wide one
    // must still be drawn with its own pipelines.
    vtkNew<vtkProperty> narrowProperty;
    narrowProperty->LightingOff();
    narrowProperty->SetPointSize(1.0);
    narrowProperty->SetSelectionPointSize(1.0);
    left->SetProperty(narrowProperty);
    left->VisibilityOff();
    if (!CheckSelection(renderer, { right }))
    {
      return false;
    }
    right->VisibilityOff();
    left->VisibilityOn();
    window->Render();
    right->VisibilityOn();
    return CheckSelection(renderer, { left, right });
  }

  if (scenario == Scenario::SelectBeforeFirstRender)
  {
    // The first actor builds selection pipelines and keeps them while the second one
    // alone draws a surface. When both are selected again, the first actor synchronizes
    // the delegate without rebuilding its pipelines, and the second one must still be
    // drawn with selection pipelines.
    if (!CheckSelection(renderer, { left, right }))
    {
      return false;
    }
    left->VisibilityOff();
    window->Render();
    left->VisibilityOn();
    return CheckSelection(renderer, { left, right });
  }

  // Both actors share a composite delegate. Initially only the first actor
  // synchronizes it. Hiding that actor makes the second one cache selection
  // pipelines, followed by surface pipelines on the ordinary render.
  window->Render();
  left->VisibilityOff();
  if (!CheckSelection(renderer, { right }))
  {
    return false;
  }
  window->Render();

  // The first actor now synchronizes the delegate for point selection. The
  // second actor must use those pipelines, not its cached surface pipelines.
  left->VisibilityOn();
  if (!CheckSelection(renderer, { left, right }))
  {
    return false;
  }
  window->Render();
  return CheckSelection(renderer, { left, right });
}
}

int TestSharedCompositeMapperSelection(int, char*[])
{
  for (const bool useBundles : { false, true })
  {
    for (const auto scenario :
      { Scenario::SelectAfterFirstRender, Scenario::SelectBeforeFirstRender,
        Scenario::DifferentPointSizes, Scenario::CompositeIds })
    {
      if (!CheckSharedMapper(useBundles, scenario))
      {
        vtkLog(ERROR,
          "Failed with render bundles " << (useBundles ? "on" : "off") << " in scenario "
                                        << static_cast<int>(scenario));
        return EXIT_FAILURE;
      }
    }
  }
  return EXIT_SUCCESS;
}
