// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

// Modifying a texture's input image in place after the first render must show the new values.

#include "vtkActor.h"
#include "vtkCamera.h"
#include "vtkImageData.h"
#include "vtkNew.h"
#include "vtkPlaneSource.h"
#include "vtkPointData.h"
#include "vtkPolyDataMapper.h"
#include "vtkProperty.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkStringFormatter.h"
#include "vtkTexture.h"
#include "vtkUnsignedCharArray.h"

#include <cstdlib>

namespace
{
bool Check(vtkRenderWindow* window, unsigned char expected, const char* label)
{
  window->Render();
  vtkNew<vtkUnsignedCharArray> pixels;
  window->GetRGBACharPixelData(50, 50, 50, 50, /*front=*/1, pixels);
  const int value = pixels->GetValue(0);
  if (value < expected - 20 || value > expected + 20)
  {
    vtk::println("{}: expected {}, got {}", label, expected, value);
    return false;
  }
  return true;
}
}

int TestTextureModifiedInput(int, char*[])
{
  vtkNew<vtkImageData> image;
  image->SetDimensions(16, 16, 1);
  vtkNew<vtkUnsignedCharArray> colors;
  colors->SetNumberOfComponents(3);
  colors->SetNumberOfTuples(16 * 16);
  colors->Fill(0);
  image->GetPointData()->SetScalars(colors);

  vtkNew<vtkTexture> texture;
  texture->InterpolateOff();
  texture->SetInputData(image);

  vtkNew<vtkPlaneSource> plane;
  vtkNew<vtkPolyDataMapper> mapper;
  mapper->SetInputConnection(plane->GetOutputPort());
  vtkNew<vtkActor> actor;
  actor->SetMapper(mapper);
  actor->SetTexture(texture);
  actor->GetProperty()->LightingOff();

  vtkNew<vtkRenderer> renderer;
  renderer->AddActor(actor);
  renderer->GetActiveCamera()->ParallelProjectionOn();
  renderer->ResetCamera();

  vtkNew<vtkRenderWindow> window;
  window->SetWindowName(__func__);
  window->SetMultiSamples(0);
  window->SetSize(100, 100);
  window->AddRenderer(renderer);

  bool ok = Check(window, 0, "first render");
  colors->Fill(255);
  colors->Modified();
  ok &= Check(window, 255, "after filling the image with white");
  colors->Fill(128);
  colors->Modified();
  ok &= Check(window, 128, "after filling the image with gray");
  return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}
