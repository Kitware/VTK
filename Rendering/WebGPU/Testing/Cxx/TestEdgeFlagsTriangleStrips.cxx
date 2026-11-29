// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

// The cell converter packs the strip flag of each cell and the edge flag of each point into one
// buffer. This test renders a mesh that has both and compares it with the same mesh after its
// strip is replaced by triangles, which must give the same image. In wireframe the triangles draw
// their shared edges twice, so a few pixels at the line ends may differ.

#include "vtkActor.h"
#include "vtkCellArray.h"
#include "vtkCompositePolyDataMapper.h"
#include "vtkDataSetAttributes.h"
#include "vtkImageData.h"
#include "vtkNew.h"
#include "vtkPartitionedDataSetCollection.h"
#include "vtkPointData.h"
#include "vtkPoints.h"
#include "vtkPolyData.h"
#include "vtkPolyDataMapper.h"
#include "vtkProperty.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkRendererCollection.h"
#include "vtkSmartPointer.h"
#include "vtkUnsignedCharArray.h"
#include "vtkWindowToImageFilter.h"

#include <cstdlib>
#include <cstring>
#include <iostream>

namespace
{
// Two quads and a strip of four triangles. With `flags`, one edge of each quad is hidden.
vtkSmartPointer<vtkPolyData> MakeMesh(bool strips, bool flags, double shift = 0.0)
{
  vtkNew<vtkPoints> points;
  const double quads[8][2] = { { 0, 0 }, { 1, 0 }, { 1, 1 }, { 0, 1 }, { 1.2, 0 }, { 2.2, 0 },
    { 2.2, 1 }, { 1.2, 1 } };
  for (const auto& point : quads)
  {
    points->InsertNextPoint(point[0] + shift, point[1], 0);
  }
  const vtkIdType strip[6] = { 8, 9, 10, 11, 12, 13 };
  for (int i = 0; i < 6; ++i)
  {
    points->InsertNextPoint(0.6 * (i / 2) + 0.2 + shift, 1.3 + 0.8 * (i % 2), 0);
  }

  vtkNew<vtkCellArray> polys;
  polys->InsertNextCell({ 0, 1, 2, 3 });
  polys->InsertNextCell({ 4, 5, 6, 7 });
  auto mesh = vtkSmartPointer<vtkPolyData>::New();
  mesh->SetPoints(points);
  if (strips)
  {
    vtkNew<vtkCellArray> cells;
    cells->InsertNextCell(6, strip);
    mesh->SetStrips(cells);
  }
  else
  {
    for (int i = 0; i < 4; ++i)
    {
      polys->InsertNextCell({ strip[i], strip[i + 1 + i % 2], strip[i + 1 + (i + 1) % 2] });
    }
  }
  mesh->SetPolys(polys);

  if (flags)
  {
    vtkNew<vtkUnsignedCharArray> edgeFlags;
    edgeFlags->SetName("EdgeFlags");
    edgeFlags->SetNumberOfTuples(points->GetNumberOfPoints());
    edgeFlags->Fill(1);
    edgeFlags->SetValue(1, 0);
    edgeFlags->SetValue(7, 0);
    mesh->GetPointData()->AddArray(edgeFlags);
    mesh->GetPointData()->SetActiveAttribute("EdgeFlags", vtkDataSetAttributes::EDGEFLAG);
  }
  return mesh;
}

vtkSmartPointer<vtkImageData> Capture(
  vtkRenderWindow* renWin, vtkPolyData* mesh, bool composite, bool wireframe)
{
  vtkNew<vtkActor> actor;
  if (composite)
  {
    // A first block with a strip and without flags offsets the cells and points of `mesh`.
    vtkNew<vtkPartitionedDataSetCollection> blocks;
    blocks->SetPartition(0, 0, MakeMesh(true, false, -2.6));
    blocks->SetPartition(1, 0, mesh);
    vtkNew<vtkCompositePolyDataMapper> mapper;
    mapper->SetInputDataObject(blocks);
    actor->SetMapper(mapper);
  }
  else
  {
    vtkNew<vtkPolyDataMapper> mapper;
    mapper->SetInputData(mesh);
    actor->SetMapper(mapper);
  }
  auto* property = actor->GetProperty();
  property->SetColor(0.3, 0.3, 0.8);
  property->SetEdgeColor(1, 1, 0);
  property->SetLineWidth(3);
  property->LightingOff();
  if (wireframe)
  {
    property->SetRepresentationToWireframe();
  }
  else
  {
    property->EdgeVisibilityOn();
  }

  auto* renderer = renWin->GetRenderers()->GetFirstRenderer();
  renderer->RemoveAllViewProps();
  renderer->AddActor(actor);
  renderer->ResetCamera();
  renWin->Render();

  vtkNew<vtkWindowToImageFilter> capture;
  capture->SetInput(renWin);
  capture->Update();
  auto image = vtkSmartPointer<vtkImageData>::New();
  image->DeepCopy(capture->GetOutput());
  return image;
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

int TestEdgeFlagsTriangleStrips(int, char*[])
{
  vtkNew<vtkRenderer> renderer;
  vtkNew<vtkRenderWindow> renWin;
  renWin->AddRenderer(renderer);
  renWin->SetSize(300, 300);
  renWin->SetMultiSamples(0);

  int status = EXIT_SUCCESS;
  for (const bool composite : { false, true })
  {
    for (const bool wireframe : { false, true })
    {
      const auto withStrip = Capture(renWin, MakeMesh(true, true), composite, wireframe);
      const auto withTriangles = Capture(renWin, MakeMesh(false, true), composite, wireframe);
      const auto withoutFlags = Capture(renWin, MakeMesh(true, false), composite, wireframe);
      const char* mapper = composite ? "composite" : "single";
      const char* edges = wireframe ? "wireframe" : "surface with edges";
      // A hidden edge covers hundreds of pixels in these images.
      const vtkIdType stripError = CountDifferentPixels(withStrip, withTriangles);
      if (stripError > (wireframe ? 16 : 0))
      {
        std::cerr << mapper << ", " << edges << ": the strip differs from its triangles in "
                  << stripError << " pixels\n";
        status = EXIT_FAILURE;
      }
      const vtkIdType hidden = CountDifferentPixels(withStrip, withoutFlags);
      if (hidden < 100)
      {
        std::cerr << mapper << ", " << edges << ": the edge flags change only " << hidden
                  << " pixels\n";
        status = EXIT_FAILURE;
      }
    }
  }
  renderer->RemoveAllViewProps();
  return status;
}
