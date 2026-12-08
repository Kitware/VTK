// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "vtkActor.h"
#include "vtkCamera.h"
#include "vtkCullerCollection.h"
#include "vtkGlyph3DMapper.h"
#include "vtkMultiBlockDataSet.h"
#include "vtkNew.h"
#include "vtkPlaneSource.h"
#include "vtkPoints.h"
#include "vtkPolyData.h"
#include "vtkPolyDataMapper.h"
#include "vtkProperty.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkSmartPointer.h"
#include "vtkStringFormatter.h"
#include "vtkUnsignedCharArray.h"

#include <cstdlib>

namespace
{
constexpr int Left = 25;
constexpr int Right = 75;

vtkSmartPointer<vtkPolyData> MakePlane(double x)
{
  vtkNew<vtkPlaneSource> source;
  source->SetCenter(x, 0.0, 0.0);
  source->Update();
  return source->GetOutput();
}

bool CheckPlane(vtkRenderWindow* window, int expectedX, const char* label)
{
  window->Render();
  vtkNew<vtkUnsignedCharArray> pixel;
  for (int x : { Left, Right })
  {
    window->GetRGBACharPixelData(x, 50, x, 50, /*front=*/1, pixel);
    const bool drawn = pixel->GetValue(0) > 127;
    if (drawn != (x == expectedX))
    {
      vtk::println("{}: expected red at x={} to be {}, got {}", label, x, x == expectedX ? 255 : 0,
        pixel->GetValue(0));
      return false;
    }
  }
  return true;
}
}

int TestPolyDataMapperInputUpdates(int, char*[])
{
  auto left = MakePlane(-0.5);
  vtkNew<vtkPolyDataMapper> mapper;
  mapper->SetInputData(MakePlane(0.5));
  vtkNew<vtkActor> actor;
  actor->SetMapper(mapper);
  actor->GetProperty()->LightingOff();

  vtkNew<vtkRenderer> renderer;
  // The mapper must update the pipeline even when nothing asks for the actor's bounds.
  renderer->GetCullers()->RemoveAllItems();
  renderer->AddActor(actor);
  auto* camera = renderer->GetActiveCamera();
  camera->ParallelProjectionOn();
  camera->SetParallelScale(1.0);
  camera->SetPosition(0.0, 0.0, 3.0);
  camera->SetFocalPoint(0.0, 0.0, 0.0);

  vtkNew<vtkRenderWindow> window;
  window->SetWindowName(__func__);
  window->SetMultiSamples(0);
  window->SetSize(100, 100);
  window->AddRenderer(renderer);

  bool ok = CheckPlane(window, Right, "first input");
  mapper->SetInputData(left);
  ok &= CheckPlane(window, Left, "replaced data");

  vtkNew<vtkPlaneSource> source;
  source->SetCenter(0.5, 0.0, 0.0);
  mapper->SetInputConnection(source->GetOutputPort());
  ok &= CheckPlane(window, Right, "new connection");
  source->SetCenter(-0.5, 0.0, 0.0);
  ok &= CheckPlane(window, Left, "modified source");

  mapper->StaticOn();
  source->SetCenter(0.5, 0.0, 0.0);
  ok &= CheckPlane(window, Left, "static input");
  mapper->StaticOff();
  ok &= CheckPlane(window, Right, "resumed pipeline updates");

  vtkNew<vtkPolyData> empty;
  mapper->SetInputData(empty);
  ok &= CheckPlane(window, -1, "empty input");
  mapper->SetInputData(left);
  ok &= CheckPlane(window, Left, "restored input");

  vtkNew<vtkPoints> points;
  points->InsertNextPoint(0.0, 0.0, 0.0);
  vtkNew<vtkPolyData> glyphInput;
  glyphInput->SetPoints(points);
  vtkNew<vtkMultiBlockDataSet> glyph;
  glyph->SetBlock(0, MakePlane(0.5));
  vtkNew<vtkMultiBlockDataSet> sources;
  sources->SetBlock(0, glyph);
  vtkNew<vtkGlyph3DMapper> glyphMapper;
  glyphMapper->SetInputData(glyphInput);
  glyphMapper->SetSourceTableTree(sources);
  glyphMapper->UseSourceTableTreeOn();
  actor->SetMapper(glyphMapper);
  ok &= CheckPlane(window, Right, "composite glyph");
  // Changing the scale also replaces the shallow-copied leaves of the composite source.
  glyphMapper->SetScaleFactor(1.5);
  ok &= CheckPlane(window, Right, "scaled composite glyph");
  glyph->SetBlock(0, left);
  ok &= CheckPlane(window, Left, "replaced glyph source mesh");
  return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}
