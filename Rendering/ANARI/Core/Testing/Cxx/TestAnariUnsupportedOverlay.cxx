// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "vtkActor.h"
#include "vtkAnariTestUtilities.h"
#include "vtkConeSource.h"
#include "vtkLogger.h"
#include "vtkNew.h"
#include "vtkPolyDataMapper.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkSphereSource.h"
#include "vtkUnsignedCharArray.h"

#include <cstdlib>

namespace
{
constexpr int Size = 200;

// Renders a sphere, then adds a 3D prop in an extra layer and renders again,
// reading back each frame.
void RenderWithoutAndWithLayerActor(
  bool useDebugDevice, vtkUnsignedCharArray* without, vtkUnsignedCharArray* with)
{
  vtkNew<vtkSphereSource> sphere;
  vtkNew<vtkPolyDataMapper> mapper;
  mapper->SetInputConnection(sphere->GetOutputPort());
  vtkNew<vtkActor> actor;
  actor->SetMapper(mapper);

  vtkNew<vtkRenderer> renderer;
  renderer->AddActor(actor);
  renderer->SetBackground(0.1, 0.1, 0.2);

  // Only the first renderer's 3D scene goes through ANARI, so the pure-ANARI
  // window can't draw this one.
  vtkNew<vtkConeSource> cone;
  vtkNew<vtkPolyDataMapper> layerMapper;
  layerMapper->SetInputConnection(cone->GetOutputPort());
  vtkNew<vtkActor> layerActor;
  layerActor->SetMapper(layerMapper);
  vtkNew<vtkRenderer> layer;
  layer->SetLayer(1);

  vtkNew<vtkRenderWindow> renderWindow;
  renderWindow->SetSize(Size, Size);
  renderWindow->SetNumberOfLayers(2);
  renderWindow->AddRenderer(renderer);
  renderWindow->AddRenderer(layer);
  vtkAnariTestUtilities::SetParameterDefaults(
    renderWindow, useDebugDevice, "TestAnariUnsupportedOverlay");
  renderWindow->Render();
  renderWindow->GetRGBACharPixelData(0, 0, Size - 1, Size - 1, 1, without);
  layer->AddActor(layerActor);
  renderWindow->Render();
  renderWindow->GetRGBACharPixelData(0, 0, Size - 1, Size - 1, 1, with);
}
}

/**
 * Unsupported props are skipped: the frame is exactly what the same scene
 * renders without them.
 */
int TestAnariUnsupportedOverlay(int argc, char* argv[])
{
  bool useDebugDevice = false;
  for (int i = 0; i < argc; i++)
  {
    if (!strcmp(argv[i], "--trace"))
    {
      useDebugDevice = true;
    }
  }

  vtkNew<vtkUnsignedCharArray> without, with;
  RenderWithoutAndWithLayerActor(useDebugDevice, without, with);

  if (without->GetNumberOfValues() != with->GetNumberOfValues())
  {
    vtkLogF(ERROR, "Readback sizes differ");
    return EXIT_FAILURE;
  }
  // The sphere covers the image center.
  constexpr int mid = Size / 2;
  const unsigned char* center = with->GetPointer((mid * Size + mid) * 4);
  if (center[0] < 128)
  {
    vtkLogF(ERROR, "3D content missing: center pixel red channel is %d", center[0]);
    return EXIT_FAILURE;
  }
  int differing = 0;
  for (vtkIdType i = 0; i < with->GetNumberOfValues(); ++i)
  {
    differing += with->GetValue(i) != without->GetValue(i);
  }
  if (differing)
  {
    vtkLogF(ERROR, "%d channel values changed by an unsupported prop", differing);
    return EXIT_FAILURE;
  }
  return EXIT_SUCCESS;
}
