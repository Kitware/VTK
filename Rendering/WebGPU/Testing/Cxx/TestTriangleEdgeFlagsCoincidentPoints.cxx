// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

// Polygons with hidden edges normally draw their boundaries continuously. When that path is not
// available, the edges of each triangle come from the cell converter, which drops the vertices
// coincident with the one before them before ear clipping a polygon. The edge that follows a run
// of such vertices starts at the last of them and must take its flag. This test turns the
// continuous path off and compares hexagons with repeated vertices with the same hexagons
// without them, whose edges carry the flags that must show.

#include "vtkActor.h"
#include "vtkCamera.h"
#include "vtkCellArray.h"
#include "vtkDataSetAttributes.h"
#include "vtkImageData.h"
#include "vtkMath.h"
#include "vtkNew.h"
#include "vtkObjectFactory.h"
#include "vtkPointData.h"
#include "vtkPoints.h"
#include "vtkPolyData.h"
#include "vtkProperty.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkSmartPointer.h"
#include "vtkUnsignedCharArray.h"
#include "vtkWebGPUPolyDataMapper.h"
#include "vtkWindowToImageFilter.h"

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <vector>

namespace
{
// Draws the edges of each triangle, as when continuous boundaries exceed device limits.
class vtkTriangleEdgesMapper : public vtkWebGPUPolyDataMapper
{
public:
  static vtkTriangleEdgesMapper* New();
  vtkTypeMacro(vtkTriangleEdgesMapper, vtkWebGPUPolyDataMapper);

protected:
  std::vector<vtkPolyData*> GetBoundaryEdgeInputs() override { return {}; }
};
vtkStandardNewMacro(vtkTriangleEdgesMapper);

struct Corner
{
  int Vertex; // which of the six hexagon vertices
  unsigned char Flag;
};

// Hexagons side by side. Each lists its corners in order; a corner can repeat a vertex.
vtkSmartPointer<vtkPolyData> MakeHexagons(const std::vector<std::vector<Corner>>& hexagons)
{
  vtkNew<vtkPoints> points;
  vtkNew<vtkCellArray> polygons;
  vtkNew<vtkUnsignedCharArray> edgeFlags;
  edgeFlags->SetName("EdgeFlags");
  for (std::size_t h = 0; h < hexagons.size(); ++h)
  {
    std::vector<vtkIdType> ids;
    for (const auto& corner : hexagons[h])
    {
      const double angle = vtkMath::Pi() / 3 * corner.Vertex;
      ids.push_back(points->InsertNextPoint(2.5 * h + std::cos(angle), std::sin(angle), 0));
      edgeFlags->InsertNextValue(corner.Flag);
    }
    polygons->InsertNextCell(static_cast<vtkIdType>(ids.size()), ids.data());
  }
  auto mesh = vtkSmartPointer<vtkPolyData>::New();
  mesh->SetPoints(points);
  mesh->SetPolys(polygons);
  mesh->GetPointData()->AddArray(edgeFlags);
  mesh->GetPointData()->SetActiveAttribute("EdgeFlags", vtkDataSetAttributes::EDGEFLAG);
  return mesh;
}

vtkSmartPointer<vtkActor> MakeActor(vtkPolyData* mesh)
{
  vtkNew<vtkTriangleEdgesMapper> mapper;
  mapper->SetInputData(mesh);
  auto actor = vtkSmartPointer<vtkActor>::New();
  actor->SetMapper(mapper);
  auto* property = actor->GetProperty();
  property->SetColor(0.3, 0.3, 0.8);
  property->SetEdgeColor(1, 1, 0);
  property->SetLineWidth(4);
  property->EdgeVisibilityOn();
  property->LightingOff();
  return actor;
}

vtkSmartPointer<vtkImageData> Show(vtkRenderWindow* renWin, vtkRenderer* renderer, vtkActor* actor)
{
  if (!renderer->HasViewProp(actor))
  {
    renderer->RemoveAllViewProps();
    renderer->AddActor(actor);
    renderer->ResetCamera();
    renderer->GetActiveCamera()->Zoom(2.5);
  }
  renWin->Render();

  vtkNew<vtkWindowToImageFilter> capture;
  capture->SetInput(renWin);
  capture->Update();
  auto image = vtkSmartPointer<vtkImageData>::New();
  image->DeepCopy(capture->GetOutput());
  return image;
}

vtkSmartPointer<vtkImageData> Capture(
  vtkRenderWindow* renWin, vtkRenderer* renderer, vtkPolyData* mesh)
{
  return Show(renWin, renderer, MakeActor(mesh));
}

vtkIdType CountDifferentPixels(vtkImageData* a, vtkImageData* b)
{
  auto* x = vtkUnsignedCharArray::SafeDownCast(a->GetPointData()->GetScalars());
  auto* y = vtkUnsignedCharArray::SafeDownCast(b->GetPointData()->GetScalars());
  const int components = x->GetNumberOfComponents();
  vtkIdType count = 0;
  for (vtkIdType i = 0; i < x->GetNumberOfTuples(); ++i)
  {
    count +=
      std::memcmp(x->GetPointer(components * i), y->GetPointer(components * i), components) != 0;
  }
  return count;
}
}

int TestTriangleEdgeFlagsCoincidentPoints(int, char*[])
{
  // 1. The edge after a repeated vertex is visible although the first copy hides its edge.
  // 2. The edge after a repeated vertex is hidden although the first copy shows its edge.
  // 3. The closing edge follows a repeated vertex, then a copy of the first vertex.
  const auto repeated = MakeHexagons({
    { { 0, 1 }, { 1, 1 }, { 2, 0 }, { 2, 1 }, { 3, 1 }, { 4, 1 }, { 5, 1 } },
    { { 0, 1 }, { 1, 1 }, { 2, 1 }, { 2, 0 }, { 3, 1 }, { 4, 1 }, { 5, 1 } },
    { { 0, 1 }, { 1, 1 }, { 2, 1 }, { 3, 1 }, { 4, 1 }, { 5, 0 }, { 5, 1 }, { 0, 0 } },
  });
  const auto expected = MakeHexagons({
    { { 0, 1 }, { 1, 1 }, { 2, 1 }, { 3, 1 }, { 4, 1 }, { 5, 1 } },
    { { 0, 1 }, { 1, 1 }, { 2, 0 }, { 3, 1 }, { 4, 1 }, { 5, 1 } },
    { { 0, 1 }, { 1, 1 }, { 2, 1 }, { 3, 1 }, { 4, 1 }, { 5, 1 } },
  });

  vtkNew<vtkRenderer> renderer;
  vtkNew<vtkRenderWindow> renWin;
  renWin->AddRenderer(renderer);
  renWin->SetSize(600, 200);
  renWin->SetMultiSamples(0);

  int status = EXIT_SUCCESS;
  const auto actual = Capture(renWin, renderer, repeated);
  const auto reference = Capture(renWin, renderer, expected);
  const vtkIdType error = CountDifferentPixels(actual, reference);
  if (error != 0)
  {
    std::cerr << "Repeated vertices change the triangle edges in " << error << " pixels\n";
    status = EXIT_FAILURE;
  }
  // The hidden edge of the second hexagon covers many pixels.
  const auto visible = MakeHexagons({
    { { 0, 1 }, { 1, 1 }, { 2, 1 }, { 3, 1 }, { 4, 1 }, { 5, 1 } },
    { { 0, 1 }, { 1, 1 }, { 2, 1 }, { 3, 1 }, { 4, 1 }, { 5, 1 } },
    { { 0, 1 }, { 1, 1 }, { 2, 1 }, { 3, 1 }, { 4, 1 }, { 5, 1 } },
  });
  if (CountDifferentPixels(reference, Capture(renWin, renderer, visible)) < 50)
  {
    std::cerr << "The edge flags do not show\n";
    status = EXIT_FAILURE;
  }

  // Moving the repeated last point onto the first one keeps the triangles, but the closing edge
  // then starts at the first copy of the last point, which hides it.
  const auto moving =
    MakeHexagons({ { { 0, 1 }, { 1, 1 }, { 2, 1 }, { 3, 0 }, { 4, 1 }, { 5, 0 }, { 5, 1 } } });
  const auto actor = MakeActor(moving);
  const auto before = Show(renWin, renderer, actor);
  double first[3];
  moving->GetPoint(0, first);
  moving->GetPoints()->SetPoint(6, first);
  moving->GetPoints()->Modified();
  const auto moved = Show(renWin, renderer, actor);
  vtkNew<vtkPolyData> copy;
  copy->DeepCopy(moving);
  const vtkIdType movedError = CountDifferentPixels(moved, Capture(renWin, renderer, copy));
  if (movedError != 0)
  {
    std::cerr << "Moving a point leaves the triangle edges of a new mapper in " << movedError
              << " pixels\n";
    status = EXIT_FAILURE;
  }
  if (CountDifferentPixels(before, moved) < 50)
  {
    std::cerr << "Moving a point does not hide the closing edge\n";
    status = EXIT_FAILURE;
  }
  renderer->RemoveAllViewProps();
  return status;
}
