// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "vtkCamera.h"
#include "vtkCellArray.h"
#include "vtkNew.h"
#include "vtkPoints.h"
#include "vtkPolyData.h"
#include "vtkProperty.h"
#include "vtkSlangShaderManager.h"
#include "vtkSmartPointer.h"
#include "vtkUnsignedCharArray.h"
#include "vtkWebGPUActor.h"
#include "vtkWebGPUPolyDataMapper.h"
#include "vtkWebGPURenderWindow.h"
#include "vtkWebGPURenderer.h"
#include "vtkWebGPUShaderProperty.h"

#include <cstdlib>
#include <iostream>

namespace
{
constexpr int Size = 200;

vtkSmartPointer<vtkWebGPUActor> AddActor(
  vtkWebGPURenderer* renderer, vtkPolyData* data, double r, double g, double b, bool useSlang)
{
  vtkNew<vtkWebGPUPolyDataMapper> mapper;
  mapper->SetInputData(data);
  vtkNew<vtkWebGPUShaderProperty> shader;
  shader->SetUseSlang(useSlang);
  auto actor = vtkSmartPointer<vtkWebGPUActor>::New();
  actor->SetMapper(mapper);
  actor->SetShaderProperty(shader);
  actor->GetProperty()->SetColor(r, g, b);
  renderer->AddActor(actor);
  return actor;
}

bool CheckRendering(bool useSlang)
{
  vtkNew<vtkWebGPURenderWindow> window;
  window->SetMultiSamples(0);
  window->SetSize(Size, Size);
  window->SetShowWindow(false);
  window->SetUseOffScreenBuffers(true);
  vtkNew<vtkWebGPURenderer> renderer;
  window->AddRenderer(renderer);
  renderer->SetBackground(0, 0, 0);
  vtkCamera* camera = renderer->GetActiveCamera();
  camera->SetPosition(0, 0, 4);
  camera->SetFocalPoint(0, 0, 0);
  camera->ParallelProjectionOn();
  camera->SetParallelScale(1);
  camera->SetClippingRange(1, 8);

  // One world unit covers 100 pixels. The red tube bends at (150, 100).
  // Its second line points straight at the camera at (165, 45).
  vtkNew<vtkPoints> points;
  points->InsertNextPoint(-0.5, 0, 0);
  points->InsertNextPoint(0.5, 0, 0);
  points->InsertNextPoint(0.5, 0.5, 0);
  points->InsertNextPoint(0.65, -0.55, 0);
  points->InsertNextPoint(0.65, -0.55, 0.25);
  vtkNew<vtkCellArray> lines;
  lines->InsertNextCell({ 0, 1, 2 });
  lines->InsertNextCell({ 3, 4 });
  vtkNew<vtkPolyData> redData;
  redData->SetPoints(points);
  redData->SetLines(lines);
  auto red = AddActor(renderer, redData, 1, 0, 0, useSlang);
  red->GetProperty()->SetLineWidth(40);

  // The green centerline is closer, but its radius is only 0.04. The red
  // surface reaches z=0.20 at the crossing, ahead of green at z=0.12.
  vtkNew<vtkPoints> greenPoints;
  greenPoints->InsertNextPoint(0, -0.35, 0.08);
  greenPoints->InsertNextPoint(0, 0.50, 0.08);
  vtkNew<vtkCellArray> greenLine;
  greenLine->InsertNextCell({ 0, 1 });
  vtkNew<vtkPolyData> greenData;
  greenData->SetPoints(greenPoints);
  greenData->SetLines(greenLine);
  auto green = AddActor(renderer, greenData, 0, 1, 0, useSlang);
  green->GetProperty()->SetLineWidth(8);
  green->GetProperty()->RenderLinesAsTubesOn();

  vtkNew<vtkPoints> center;
  const vtkIdType centerId = center->InsertNextPoint(0, -0.55, 0);
  vtkNew<vtkCellArray> vertex;
  vertex->InsertNextCell(1, &centerId);
  vtkNew<vtkPolyData> blueData;
  blueData->SetPoints(center);
  blueData->SetVerts(vertex);
  auto blue = AddActor(renderer, blueData, 0, 0, 1, useSlang);
  blue->GetProperty()->SetPointSize(32);

  vtkNew<vtkUnsignedCharArray> pixels;
  auto capture = [&]()
  {
    window->Render();
    return window->GetPixelData(0, 0, Size - 1, Size - 1, 1, pixels, 0) &&
      pixels->GetNumberOfTuples() == Size * Size;
  };
  auto channel = [&](int x, int y, int c) -> int
  { return pixels->GetTypedComponent(y * Size + x, c); };

  // Toggle the impostors on the same actors. With no input normals, flat points
  // and lines have uniform color and the curved surfaces have shading.
  for (bool curved : { false, true })
  {
    red->GetProperty()->SetRenderLinesAsTubes(curved);
    blue->GetProperty()->SetRenderPointsAsSpheres(curved);
    if (!capture())
    {
      return false;
    }
    const int redCenter = channel(70, 100, 0), redSide = channel(70, 115, 0);
    const int blueCenter = channel(100, 45, 2), blueSide = channel(112, 45, 2);
    if (redCenter < 150 || blueCenter < 150 || redSide < 20 || blueSide < 20 ||
      (curved ? (redCenter - redSide < 25 || blueCenter - blueSide < 25)
              : (redCenter != redSide || blueCenter != blueSide)))
    {
      std::cerr << (useSlang ? "Slang" : "WGSL") << " lighting with curved=" << curved
                << ": red center/side " << redCenter << "/" << redSide << ", blue center/side "
                << blueCenter << "/" << blueSide << "\n";
      return false;
    }
  }

  if (useSlang)
  {
    for (auto join : { vtkProperty::LineJoinType::NoJoin, vtkProperty::LineJoinType::MiterJoin,
           vtkProperty::LineJoinType::RoundCapRoundJoin })
    {
      red->GetProperty()->SetLineJoin(join);
      if (!capture())
      {
        return false;
      }
      // On the red tube's shoulder the thinner green tube comes back into view.
      // Check the free cap, outside of the bend, and the camera-aligned line too.
      if (channel(100, 100, 0) < 150 || channel(100, 118, 1) < 150 || channel(40, 100, 0) < 100 ||
        channel(160, 90, 0) < 100 || channel(165, 45, 0) < 150 || channel(32, 86, 0) > 20)
      {
        std::cerr << "Slang join " << static_cast<int>(join)
                  << ", red at crossing / green at shoulder: " << channel(100, 100, 0) << " / "
                  << channel(100, 118, 1)
                  << ", red at cap / bend / end-on / outside: " << channel(40, 100, 0) << " / "
                  << channel(160, 90, 0) << " / " << channel(165, 45, 0) << " / "
                  << channel(32, 86, 0) << "\n";
        return false;
      }
    }
  }
  return true;
}
}

int TestWebGPUImpostorRendering(int, char*[])
{
  bool ok = CheckRendering(false);
  if (vtkSlangShaderManager::IsSlangAvailable())
  {
    ok = CheckRendering(true) && ok;
  }
  return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}
