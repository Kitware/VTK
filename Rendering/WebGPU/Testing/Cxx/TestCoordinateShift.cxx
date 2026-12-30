// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

// The mapper subtracts a shift from points far from the origin before it converts them to float,
// and the actor adds the shift back. Draws each scene with and without a shift, and checks that
// the images match.

#include "vtkActor.h"
#include "vtkCamera.h"
#include "vtkCellArray.h"
#include "vtkCellData.h"
#include "vtkCompositePolyDataMapper.h"
#include "vtkFloatArray.h"
#include "vtkIdTypeArray.h"
#include "vtkImageData.h"
#include "vtkNew.h"
#include "vtkPartitionedDataSet.h"
#include "vtkPointData.h"
#include "vtkPoints.h"
#include "vtkPolyData.h"
#include "vtkPolyDataMapper.h"
#include "vtkProperty.h"
#include "vtkRecoverGeometryWireframe.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkRendererCollection.h"
#include "vtkSmartPointer.h"
#include "vtkUnsignedCharArray.h"
#include "vtkWindowToImageFilter.h"

#include <cstdlib>
#include <iostream>
#include <vector>

namespace
{
constexpr int Size = 200;
using Method = vtkPolyDataMapper::ShiftScaleMethodType;

// A square of 8 x 8 cells, split into triangles, whose lower left corner is at (x, y).
vtkSmartPointer<vtkPolyData> MakeSquare(double x, double y, double width, bool normals = false)
{
  constexpr int resolution = 8;
  vtkNew<vtkPoints> points;
  points->SetDataType(VTK_DOUBLE);
  vtkNew<vtkFloatArray> normalArray;
  normalArray->SetName("Normals");
  normalArray->SetNumberOfComponents(3);
  for (int j = 0; j <= resolution; ++j)
  {
    for (int i = 0; i <= resolution; ++i)
    {
      points->InsertNextPoint(x + width * i / resolution, y + width * j / resolution, 0.0);
      normalArray->InsertNextTuple3(0.0, 0.0, 1.0);
    }
  }
  vtkNew<vtkCellArray> polys;
  vtkNew<vtkIdTypeArray> owners;
  owners->SetName("Owners");
  for (int j = 0; j < resolution; ++j)
  {
    for (int i = 0; i < resolution; ++i)
    {
      const vtkIdType a = j * (resolution + 1) + i;
      const vtkIdType d = a + resolution + 1;
      polys->InsertNextCell({ a, a + 1, d + 1 });
      polys->InsertNextCell({ a, d + 1, d });
      // Four owners, to draw the edges of a 2 x 2 grid.
      const vtkIdType owner = (2 * i / resolution) + 2 * (2 * j / resolution);
      owners->InsertNextValue(owner);
      owners->InsertNextValue(owner);
    }
  }
  auto square = vtkSmartPointer<vtkPolyData>::New();
  square->SetPoints(points);
  square->SetPolys(polys);
  square->GetCellData()->AddArray(owners);
  if (normals)
  {
    square->GetPointData()->SetNormals(normalArray);
  }
  return square;
}

// Draw the actors with parallel cameras that look at (x, y), and are `height` high. They share a
// renderer, or each has its own, side by side.
vtkSmartPointer<vtkImageData> Draw(
  const std::vector<vtkActor*>& actors, double x, double y, double height, bool sideBySide = false)
{
  vtkNew<vtkRenderWindow> window;
  window->SetMultiSamples(0);
  window->SetSize(Size, Size);
  const std::size_t numberOfRenderers = sideBySide ? actors.size() : 1;
  for (std::size_t i = 0; i < numberOfRenderers; ++i)
  {
    vtkNew<vtkRenderer> renderer;
    renderer->SetViewport(static_cast<double>(i) / numberOfRenderers, 0.0,
      static_cast<double>(i + 1) / numberOfRenderers, 1.0);
    auto* camera = renderer->GetActiveCamera();
    camera->ParallelProjectionOn();
    camera->SetParallelScale(0.5 * height);
    camera->SetFocalPoint(x, y, 0.0);
    camera->SetPosition(x, y, 1.0);
    camera->SetClippingRange(0.5, 1.5);
    window->AddRenderer(renderer);
  }
  for (std::size_t i = 0; i < actors.size(); ++i)
  {
    auto* property = actors[i]->GetProperty();
    property->SetColor(1.0, 1.0, 1.0);
    property->SetEdgeColor(1.0, 0.0, 0.0);
    property->SetLineWidth(3);
    property->LightingOff();
    auto* renderers = window->GetRenderers();
    vtkRenderer::SafeDownCast(renderers->GetItemAsObject(sideBySide ? static_cast<int>(i) : 0))
      ->AddActor(actors[i]);
  }
  window->Render();
  vtkNew<vtkWindowToImageFilter> grab;
  grab->SetInput(window);
  grab->ReadFrontBufferOff();
  grab->Update();
  auto image = vtkSmartPointer<vtkImageData>::New();
  image->DeepCopy(grab->GetOutput());
  return image;
}

// Check that the images match, and that the expected one shows something.
bool Match(const char* what, vtkImageData* expected, vtkImageData* actual)
{
  auto* a = vtkUnsignedCharArray::SafeDownCast(expected->GetPointData()->GetScalars());
  auto* b = vtkUnsignedCharArray::SafeDownCast(actual->GetPointData()->GetScalars());
  if (!a || !b || a->GetNumberOfTuples() != b->GetNumberOfTuples())
  {
    std::cerr << what << ": the images have different sizes.\n";
    return false;
  }
  vtkIdType lit = 0;
  vtkIdType different = 0;
  for (vtkIdType i = 0; i < a->GetNumberOfTuples(); ++i)
  {
    bool isLit = false;
    bool differs = false;
    for (int c = 0; c < 3; ++c)
    {
      isLit |= a->GetTypedComponent(i, c) > 64;
      differs |= std::abs(a->GetTypedComponent(i, c) - b->GetTypedComponent(i, c)) > 64;
    }
    lit += isLit;
    different += differs;
  }
  std::cout << what << ": " << lit << " lit pixels, " << different << " differ.\n";
  // Rounding can move an outline by a pixel.
  if (lit < Size * Size / 10 || different > lit / 20)
  {
    std::cerr << what << ": the shifted image does not match.\n";
    return false;
  }
  return true;
}

// Edges of the original faces, which a compute pass projects from the shifted points.
vtkSmartPointer<vtkImageData> DrawEdges(double offset, double width, Method method)
{
  vtkNew<vtkRecoverGeometryWireframe> recover;
  recover->SetInputData(MakeSquare(offset, 0.0, width));
  recover->SetCellIdsAttribute("Owners");
  vtkNew<vtkPolyDataMapper> mapper;
  mapper->SetInputConnection(recover->GetOutputPort());
  mapper->ScalarVisibilityOff();
  mapper->SetVBOShiftScaleMethod(method);
  vtkNew<vtkActor> actor;
  actor->SetMapper(mapper);
  actor->GetProperty()->EdgeVisibilityOn();
  // The shift and the position cancel.
  actor->SetPosition(-offset, 0.0, 0.0);
  return Draw({ actor }, 0.5 * width, 0.5 * width, 1.25 * width);
}

// The composite mapper draws a block with normals and one without in different batches, which
// share the actor.
vtkSmartPointer<vtkImageData> DrawBlocks(double offset)
{
  vtkNew<vtkPartitionedDataSet> blocks;
  blocks->SetPartition(0, MakeSquare(offset, 0.0, 1.0, true));
  blocks->SetPartition(1, MakeSquare(offset + 2.0, 1.0, 1.0, false));
  vtkNew<vtkCompositePolyDataMapper> mapper;
  mapper->SetInputDataObject(blocks);
  mapper->ScalarVisibilityOff();
  vtkNew<vtkActor> actor;
  actor->SetMapper(mapper);
  actor->SetPosition(-offset, 0.0, 0.0);
  return Draw({ actor }, 1.5, 1.0, 3.5);
}

// Two actors with different positions share a mapper, and so one copy of the points.
vtkSmartPointer<vtkImageData> DrawSharedMapper(double offset, Method method, bool sideBySide)
{
  vtkNew<vtkPolyDataMapper> mapper;
  mapper->SetInputData(MakeSquare(offset, 0.0, 1.0));
  mapper->ScalarVisibilityOff();
  mapper->SetVBOShiftScaleMethod(method);
  vtkNew<vtkActor> actor;
  actor->SetMapper(mapper);
  actor->SetPosition(-offset, 0.0, 0.0);
  vtkNew<vtkActor> other;
  other->SetMapper(mapper);
  other->SetPosition(-offset + 0.5, 1.5, 0.0);
  return Draw({ actor, other }, 0.75, 1.25, 3.0, sideBySide);
}

// A tiny square, with the camera beside it rather than the actor moved back to the origin.
vtkSmartPointer<vtkImageData> DrawTiny(double offset, bool pause = false)
{
  constexpr double width = 0.002;
  vtkNew<vtkPolyDataMapper> mapper;
  mapper->SetInputData(MakeSquare(offset, 0.0, width));
  mapper->ScalarVisibilityOff();
  mapper->SetPauseShiftScale(pause);
  vtkNew<vtkActor> actor;
  actor->SetMapper(mapper);
  // The scale of the projection is not a round number, so that multiplying it with the camera's
  // translation has to round. Composing the view and model matrices first avoids that.
  return Draw({ actor }, offset + 0.5 * width, 0.5 * width, 2.15 * width);
}
}

int TestCoordinateShift(int, char*[])
{
  constexpr double distance = 40000.0;
  bool success = true;
  success &= Match("Edges far from the origin", DrawEdges(0.0, 2.0, Method::DISABLE_SHIFT_SCALE),
    DrawEdges(distance, 2.0, Method::AUTO_SHIFT_SCALE));
  success &=
    Match("Edges that are always shifted", DrawEdges(0.0, 50.0, Method::DISABLE_SHIFT_SCALE),
      DrawEdges(0.0, 50.0, Method::ALWAYS_AUTO_SHIFT_SCALE));
  success &= Match("Blocks in different batches", DrawBlocks(0.0), DrawBlocks(distance));
  // The camera suggests a different shift for each actor.
  success &=
    Match("Actors that share a mapper", DrawSharedMapper(0.0, Method::DISABLE_SHIFT_SCALE, false),
      DrawSharedMapper(distance, Method::FOCAL_POINT_SHIFT_SCALE, false));
  success &=
    Match("Renderers that share a mapper", DrawSharedMapper(0.0, Method::DISABLE_SHIFT_SCALE, true),
      DrawSharedMapper(distance, Method::FOCAL_POINT_SHIFT_SCALE, true));
  success &= Match("Camera far from the origin", DrawTiny(0.0), DrawTiny(distance + 0.0013));
  // Pausing applies only to the methods that follow the camera, not to the default one.
  success &= Match("Paused shift scale", DrawTiny(0.0), DrawTiny(distance + 0.0013, true));
  return success ? EXIT_SUCCESS : EXIT_FAILURE;
}
