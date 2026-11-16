// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

// Shared vertices must retain their original cell and prop IDs when an opaque
// surface switches between indexed drawing and the general vertex-pulling path.

#include "vtkActor.h"
#include "vtkCamera.h"
#include "vtkCellArray.h"
#include "vtkCellData.h"
#include "vtkDataObject.h"
#include "vtkFloatArray.h"
#include "vtkHardwareSelector.h"
#include "vtkIdTypeArray.h"
#include "vtkInformation.h"
#include "vtkLogger.h"
#include "vtkMapper.h"
#include "vtkNew.h"
#include "vtkPointData.h"
#include "vtkPoints.h"
#include "vtkPolyData.h"
#include "vtkPolyDataMapper.h"
#include "vtkProp.h"
#include "vtkProperty.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkSelection.h"
#include "vtkSelectionNode.h"
#include "vtkSmartPointer.h"
#include "vtkTypeUInt32Array.h"
#include "vtkUnsignedCharArray.h"
#include "vtkWebGPURenderWindow.h"
#include "vtkWebGPURenderer.h"

#include <array>
#include <cmath>
#include <cstdlib>
#include <set>
#include <string>
#include <vector>

namespace
{
constexpr int Width = 640;
constexpr int Height = 256;
using Center = std::array<double, 3>;

struct Frame
{
  std::vector<unsigned char> Colors;
  std::vector<vtkTypeUInt32> Ids;
};

vtkSmartPointer<vtkPolyData> MakeMesh(std::vector<Center>& centers)
{
  // Scramble the point IDs so that a point index cannot stand in for either a
  // triangle-corner index or a cell ID.
  constexpr int order[9] = { 4, 0, 8, 2, 6, 1, 7, 3, 5 };
  vtkIdType ids[9];
  vtkNew<vtkPoints> points;
  vtkNew<vtkUnsignedCharArray> colors;
  colors->SetName("PointColors");
  colors->SetNumberOfComponents(3);
  vtkNew<vtkFloatArray> normals;
  normals->SetNumberOfComponents(3);
  for (int logical : order)
  {
    const int x = logical % 3;
    const int y = logical / 3;
    ids[logical] = points->InsertNextPoint(x - 1.0, y - 1.0, 0.0);
    const unsigned char color[3] = { static_cast<unsigned char>(50 + 80 * x),
      static_cast<unsigned char>(50 + 80 * y), 200 };
    colors->InsertNextTypedTuple(color);
    normals->InsertNextTuple3(0.0, 0.0, 1.0);
  }

  vtkNew<vtkCellArray> cells;
  for (int y = 0; y < 2; ++y)
  {
    for (int x = 0; x < 2; ++x)
    {
      const int a = 3 * y + x;
      const int logical[2][3] = { { a, a + 1, a + 4 }, { a, a + 4, a + 3 } };
      for (const auto& triangle : logical)
      {
        const vtkIdType cell[3] = { ids[triangle[0]], ids[triangle[1]], ids[triangle[2]] };
        cells->InsertNextCell(3, cell);
        Center center = { 0.0, 0.0, 0.0 };
        for (vtkIdType id : cell)
        {
          double point[3];
          points->GetPoint(id, point);
          center[0] += point[0] / 3.0;
          center[1] += point[1] / 3.0;
        }
        centers.push_back(center);
      }
    }
  }

  vtkSmartPointer<vtkPolyData> mesh = vtkSmartPointer<vtkPolyData>::New();
  mesh->SetPoints(points);
  mesh->SetPolys(cells);
  mesh->GetPointData()->SetScalars(colors);
  mesh->GetPointData()->SetNormals(normals);
  return mesh;
}

Frame Capture(vtkWebGPURenderWindow* window)
{
  window->Render();
  vtkNew<vtkUnsignedCharArray> colors;
  vtkNew<vtkTypeUInt32Array> ids;
  window->GetPixelData(0, 0, Width - 1, Height - 1, 0, colors, 0);
  window->GetIdsData(0, 0, Width - 1, Height - 1, ids);
  return { { colors->GetPointer(0), colors->GetPointer(0) + colors->GetNumberOfValues() },
    { ids->GetPointer(0), ids->GetPointer(0) + ids->GetNumberOfValues() } };
}

bool CheckCells(vtkWebGPURenderer* renderer, const Frame& frame,
  const std::array<vtkActor*, 2>& actors, const std::vector<Center>& centers,
  const std::string& description, vtkTypeUInt32 cellOffset)
{
  if (frame.Colors.size() != Width * Height * 3 || frame.Ids.size() != Width * Height * 4)
  {
    vtkLog(ERROR, << description << ": incomplete color or ID readback");
    return false;
  }
  for (std::size_t actorId = 0; actorId < actors.size(); ++actorId)
  {
    for (std::size_t cellId = 0; cellId < centers.size(); ++cellId)
    {
      const auto& center = centers[cellId];
      const auto* position = actors[actorId]->GetPosition();
      renderer->SetWorldPoint(center[0] + position[0], center[1] + position[1], 0.0, 1.0);
      renderer->WorldToDisplay();
      const auto* display = renderer->GetDisplayPoint();
      const int x = static_cast<int>(std::floor(display[0]));
      const int y = static_cast<int>(std::floor(display[1]));
      if (x < 0 || x >= Width || y < 0 || y >= Height)
      {
        vtkLog(ERROR, << description << ": cell " << cellId << " of actor " << actorId
                      << " projects outside the image at (" << x << ", " << y << ")");
        return false;
      }
      const auto offset = static_cast<std::size_t>(4 * (y * Width + x));
      if (frame.Ids[offset] != cellId + cellOffset + 1 || frame.Ids[offset + 1] != actorId + 1)
      {
        vtkLog(ERROR, << description << ": cell " << cellId << " of actor " << actorId
                      << " at pixel (" << x << ", " << y << ") expected stored cell/prop IDs ("
                      << cellId + cellOffset + 1 << ", " << actorId + 1 << "), got ("
                      << frame.Ids[offset] << ", " << frame.Ids[offset + 1] << ")");
        return false;
      }
    }
  }
  return true;
}

bool CheckSelection(vtkWebGPURenderer* renderer, const std::array<vtkActor*, 2>& actors,
  int association, const std::string& description)
{
  vtkNew<vtkHardwareSelector> selector;
  selector->SetRenderer(renderer);
  selector->SetFieldAssociation(association);
  selector->SetArea(0, 0, Width - 1, Height - 1);
  auto selection = vtk::TakeSmartPointer(selector->Select());
  if (!selection || selection->GetNumberOfNodes() != actors.size())
  {
    vtkLog(ERROR, << description << ": selection did not report both actors");
    return false;
  }
  const int count = association == vtkDataObject::FIELD_ASSOCIATION_POINTS ? 9 : 8;
  std::set<vtkProp*> selectedProps;
  for (unsigned int nodeId = 0; nodeId < selection->GetNumberOfNodes(); ++nodeId)
  {
    auto* node = selection->GetNode(nodeId);
    auto* prop = vtkProp::SafeDownCast(node->GetProperties()->Get(vtkSelectionNode::PROP()));
    auto* ids = vtkArrayDownCast<vtkIdTypeArray>(node->GetSelectionList());
    std::set<vtkIdType> selected;
    if (ids)
    {
      for (vtkIdType i = 0; i < ids->GetNumberOfValues(); ++i)
      {
        selected.insert(ids->GetValue(i));
      }
    }
    bool valid = (prop == actors[0] || prop == actors[1]) && selectedProps.insert(prop).second;
    valid = valid && selected.size() == static_cast<std::size_t>(count);
    for (int id = 0; id < count; ++id)
    {
      valid = valid && selected.count(id) == 1;
    }
    if (!valid)
    {
      vtkLog(ERROR, << description << ": selection changed original point/cell IDs");
      return false;
    }
  }
  return true;
}

bool CheckState(vtkWebGPURenderWindow* window, vtkWebGPURenderer* renderer,
  const std::array<vtkActor*, 2>& actors, const std::vector<Center>& centers,
  const std::string& description, vtkTypeUInt32 cellOffset = 0, bool checkSelection = true)
{
  renderer->UseRenderBundlesOff();
  const auto direct = Capture(window);
  if (!CheckCells(renderer, direct, actors, centers, description + " direct", cellOffset))
  {
    return false;
  }
  renderer->UseRenderBundlesOn();
  const auto bundled = Capture(window);
  const auto reused = Capture(window);
  if (direct.Colors != bundled.Colors || direct.Ids != bundled.Ids ||
    bundled.Colors != reused.Colors || bundled.Ids != reused.Ids)
  {
    vtkLog(ERROR, << description << ": direct, recorded and reused bundles differ");
    return false;
  }
  if (!checkSelection)
  {
    return true;
  }
  if (!CheckSelection(renderer, actors, vtkDataObject::FIELD_ASSOCIATION_CELLS, description) ||
    !CheckSelection(renderer, actors, vtkDataObject::FIELD_ASSOCIATION_POINTS, description))
  {
    return false;
  }
  // Point selection switches representation and pipelines. Returning to ordinary
  // rendering must restore both the color image and the retained cell-ID image.
  const auto restored = Capture(window);
  if (restored.Colors != direct.Colors || restored.Ids != direct.Ids)
  {
    vtkLog(ERROR, << description << ": point selection changed a later surface frame");
    return false;
  }
  return true;
}
}

int TestIndexedTriangles(int, char*[])
{
  std::vector<Center> centers;
  auto mesh = MakeMesh(centers);
  vtkSmartPointer<vtkFloatArray> pointNormals =
    vtkFloatArray::SafeDownCast(mesh->GetPointData()->GetNormals());
  vtkNew<vtkPolyDataMapper> mapper;
  mapper->SetInputData(mesh);
  mapper->SetScalarModeToUsePointFieldData();
  mapper->SelectColorArray("PointColors");
  mapper->SetColorModeToDirectScalars();

  vtkNew<vtkActor> left;
  vtkNew<vtkActor> right;
  const std::array<vtkActor*, 2> actors = { left, right };
  for (std::size_t i = 0; i < actors.size(); ++i)
  {
    actors[i]->SetMapper(mapper);
    actors[i]->SetPosition(i == 0 ? -1.4 : 1.4, 0.0, 0.0);
    actors[i]->GetProperty()->LightingOff();
    actors[i]->GetProperty()->SetPointSize(7.0);
    actors[i]->GetProperty()->SetEdgeColor(0.1, 0.1, 0.1);
  }
  vtkNew<vtkRenderer> baseRenderer;
  vtkNew<vtkRenderWindow> baseWindow;
  auto* renderer = vtkWebGPURenderer::SafeDownCast(baseRenderer);
  auto* window = vtkWebGPURenderWindow::SafeDownCast(baseWindow);
  if (!renderer || !window)
  {
    vtkLog(ERROR, "This test requires the WebGPU rendering backend");
    return EXIT_FAILURE;
  }
  window->SetSize(Width, Height);
  window->SetMultiSamples(0);
  window->SetShowWindow(false);
  window->SetUseOffScreenBuffers(true);
  window->AddRenderer(renderer);
  renderer->UseDeepFramebufferTransparencyOff();
  renderer->AddActor(left);
  renderer->AddActor(right);
  auto* camera = renderer->GetActiveCamera();
  camera->SetPosition(0.0, 0.0, 10.0);
  camera->SetFocalPoint(0.0, 0.0, 0.0);
  camera->ParallelProjectionOn();
  camera->SetParallelScale(1.4);
  camera->SetClippingRange(1.0, 20.0);
  vtkMapper::SetResolveCoincidentTopologyToOff();

  // One mapper serves actors using different pipeline variants in the same
  // frame. Reversing which actor needs edges must not exchange their pipelines.
  right->GetProperty()->EdgeVisibilityOn();
  if (!CheckState(window, renderer, actors, centers, "right actor has edges"))
  {
    return EXIT_FAILURE;
  }
  // Without the feature every surface takes the general path, which this test still checks,
  // but then a pass says nothing about indexed draws.
  const char* availability =
    wgpuDeviceHasFeature(window->GetDevice(), WGPUFeatureName_PrimitiveIndex)
    ? "available"
    : "not available, so only the general path is tested";
  vtkLog(INFO, "Indexed triangles are " << availability);
  left->GetProperty()->EdgeVisibilityOn();
  right->GetProperty()->EdgeVisibilityOff();
  if (!CheckState(window, renderer, actors, centers, "left actor has edges"))
  {
    return EXIT_FAILURE;
  }
  left->GetProperty()->EdgeVisibilityOff();
  if (!CheckState(window, renderer, actors, centers, "both actors use point attributes"))
  {
    return EXIT_FAILURE;
  }

  // Cell normals require the general path even though the visible surface is
  // unchanged. Restoring point normals must restore indexed eligibility.
  vtkNew<vtkFloatArray> cellNormals;
  cellNormals->SetNumberOfComponents(3);
  for (int i = 0; i < 8; ++i)
  {
    cellNormals->InsertNextTuple3(0.0, 0.0, 1.0);
  }
  mesh->GetPointData()->SetNormals(nullptr);
  mesh->GetCellData()->SetNormals(cellNormals);
  if (!CheckState(window, renderer, actors, centers, "cell normals"))
  {
    return EXIT_FAILURE;
  }
  mesh->GetCellData()->SetNormals(nullptr);
  mesh->GetPointData()->SetNormals(pointNormals);
  if (!CheckState(window, renderer, actors, centers, "point normals restored"))
  {
    return EXIT_FAILURE;
  }

  // Original polygon cell IDs include preceding vertex and line cells. The
  // shared center point keeps these extra primitives inside the surface while
  // the triangle centroids still identify unambiguous polygon fragments.
  vtkNew<vtkCellArray> vertices;
  const vtkIdType vertex = 0;
  vertices->InsertNextCell(1, &vertex);
  vtkNew<vtkCellArray> lines;
  const vtkIdType line[2] = { 0, 0 };
  lines->InsertNextCell(2, line);
  mesh->SetVerts(vertices);
  mesh->SetLines(lines);
  if (!CheckState(window, renderer, actors, centers, "nonzero polygon cell offset", 2, false))
  {
    return EXIT_FAILURE;
  }
  return EXIT_SUCCESS;
}
