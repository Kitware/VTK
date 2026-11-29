// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

// Removing the last clipping plane of a mapper must draw the whole mesh again
// for every actor that uses the mapper, and adding the same plane back must
// clip it again.

#include "vtkActor.h"
#include "vtkCamera.h"
#include "vtkLogger.h"
#include "vtkNew.h"
#include "vtkPlane.h"
#include "vtkPlaneSource.h"
#include "vtkPolyDataMapper.h"
#include "vtkProperty.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkUnsignedCharArray.h"
#include "vtkWebGPURenderWindow.h"
#include "vtkWebGPURenderer.h"

#include <cstdlib>

namespace
{
constexpr int Width = 320;
constexpr int Height = 160;

bool Check(bool useBundles)
{
  vtkNew<vtkRenderWindow> window;
  auto* wgpuWindow = vtkWebGPURenderWindow::SafeDownCast(window);
  if (!wgpuWindow)
  {
    vtkLog(ERROR, "This test requires the WebGPU rendering backend");
    return false;
  }
  window->SetSize(Width, Height);
  window->SetMultiSamples(0);
  window->SetShowWindow(false);
  window->SetUseOffScreenBuffers(true);
  vtkNew<vtkWebGPURenderer> renderer;
  renderer->SetUseRenderBundles(useBundles);
  renderer->SetBackground(0.0, 0.0, 0.0);
  window->AddRenderer(renderer);

  vtkNew<vtkPlaneSource> square;
  vtkNew<vtkPolyDataMapper> mapper;
  mapper->SetInputConnection(square->GetOutputPort());
  vtkNew<vtkActor> left;
  vtkNew<vtkActor> right;
  for (vtkActor* actor : { left.Get(), right.Get() })
  {
    actor->SetMapper(mapper);
    actor->GetProperty()->LightingOff();
    actor->GetProperty()->SetColor(1.0, 1.0, 1.0);
    renderer->AddActor(actor);
  }
  left->SetPosition(-1.0, 0.0, 0.0);
  right->SetPosition(1.0, 0.0, 0.0);
  auto* camera = renderer->GetActiveCamera();
  camera->SetPosition(0.0, 0.0, 10.0);
  camera->SetFocalPoint(0.0, 0.0, 0.0);
  camera->ParallelProjectionOn();
  camera->SetParallelScale(1.0);
  camera->SetClippingRange(1.0, 20.0);

  // Keeps the upper half of both squares.
  vtkNew<vtkPlane> plane;
  plane->SetOrigin(0.0, 0.0, 0.0);
  plane->SetNormal(0.0, 1.0, 0.0);

  const auto check = [&](bool clipped, const char* step)
  {
    window->Render();
    vtkNew<vtkUnsignedCharArray> colors;
    wgpuWindow->GetRGBACharPixelData(0, 0, Width - 1, Height - 1, 0, colors, 0);
    // The squares are 80 pixels wide and centered at x = 80 and x = 240.
    for (const int x : { 80, 240 })
    {
      const bool upper = colors->GetTypedComponent((Height / 2 + 20) * Width + x, 0) > 127;
      const bool lower = colors->GetTypedComponent((Height / 2 - 20) * Width + x, 0) > 127;
      if (!upper || lower == clipped)
      {
        vtkLog(ERROR, << step << (useBundles ? " with" : " without")
                      << " render bundles: the square at x = " << x << " has its upper half "
                      << (upper ? "drawn" : "missing") << " and its lower half "
                      << (lower ? "drawn" : "missing"));
        return false;
      }
    }
    return true;
  };

  mapper->AddClippingPlane(plane);
  if (!check(true, "First plane"))
  {
    return false;
  }
  mapper->RemoveAllClippingPlanes();
  if (!check(false, "Plane removed"))
  {
    return false;
  }
  mapper->AddClippingPlane(plane);
  if (!check(true, "Same plane added again"))
  {
    return false;
  }
  mapper->RemoveAllClippingPlanes();
  return check(false, "Plane removed again");
}
}

int TestClippingPlaneRemoval(int, char*[])
{
  return Check(false) && Check(true) ? EXIT_SUCCESS : EXIT_FAILURE;
}
