// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

// Replacing a texture's input after the first render must show the new image, including
// when the new image has a different size.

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
#include "vtkSmartPointer.h"
#include "vtkStringFormatter.h"
#include "vtkTexture.h"
#include "vtkUnsignedCharArray.h"

#include <cstdlib>

namespace
{
vtkSmartPointer<vtkImageData> MakeImage(int size, unsigned char value)
{
  auto image = vtkSmartPointer<vtkImageData>::New();
  image->SetDimensions(size, size, 1);
  vtkNew<vtkUnsignedCharArray> colors;
  colors->SetNumberOfComponents(3);
  colors->SetNumberOfTuples(static_cast<vtkIdType>(size) * size);
  colors->Fill(value);
  image->GetPointData()->SetScalars(colors);
  return image;
}

bool Check(vtkRenderWindow* window, unsigned char expected, const char* label)
{
  window->Render();
  vtkNew<vtkUnsignedCharArray> pixels;
  window->GetRGBACharPixelData(50, 50, 50, 50, /*front=*/1, pixels);
  const int value = pixels->GetValue(0);
  if (std::abs(value - static_cast<int>(expected)) > 20)
  {
    vtk::println("{}: expected {}, got {}", label, expected, value);
    return false;
  }
  return true;
}
}

int TestTextureReplacedInput(int, char*[])
{
  // All images exist before the first render, so none is newer than the upload.
  auto black = MakeImage(8, 0);
  auto white = MakeImage(16, 255);
  auto gray = MakeImage(16, 128);

  vtkNew<vtkTexture> texture;
  texture->InterpolateOff();
  texture->SetInputData(black);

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
  texture->SetInputData(white);
  ok &= Check(window, 255, "after replacing the input with a larger image");
  texture->SetInputData(gray);
  ok &= Check(window, 128, "after replacing the input with a same-size image");
  texture->SetInputData(black);
  ok &= Check(window, 0, "after restoring the first input");
  return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}
