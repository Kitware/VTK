// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#ifndef vtkWebGPUStereoTestHelpers_h
#define vtkWebGPUStereoTestHelpers_h

#include "vtkActor.h"
#include "vtkCamera.h"
#include "vtkNew.h"
#include "vtkPolyDataMapper.h"
#include "vtkProperty.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkSmartPointer.h"
#include "vtkSphereSource.h"
#include "vtkUnsignedCharArray.h"

#include <iostream>

namespace vtkWebGPUStereoTest
{
inline void AddScene(vtkRenderer* renderer)
{
  renderer->SetBackground(0.1, 0.2, 0.4);
  const double centers[3][3] = { { -0.8, -0.4, -1.0 }, { 0.6, 0.7, 0.0 }, { 0.2, -0.5, 1.0 } };
  const double colors[3][3] = { { 0.9, 0.2, 0.1 }, { 0.2, 0.8, 0.3 }, { 0.3, 0.1, 0.9 } };
  for (int i = 0; i < 3; ++i)
  {
    vtkNew<vtkSphereSource> source;
    source->SetCenter(centers[i]);
    source->SetRadius(0.5);
    source->SetThetaResolution(32);
    source->SetPhiResolution(32);
    vtkNew<vtkPolyDataMapper> mapper;
    mapper->SetInputConnection(source->GetOutputPort());
    vtkNew<vtkActor> actor;
    actor->SetMapper(mapper);
    actor->GetProperty()->SetColor(colors[i][0], colors[i][1], colors[i][2]);
    renderer->AddActor(actor);
  }
  renderer->GetActiveCamera()->SetPosition(0.0, 0.0, 10.0);
  renderer->GetActiveCamera()->SetFocalPoint(0.0, 0.0, 0.0);
  renderer->ResetCameraClippingRange();
}

inline vtkSmartPointer<vtkUnsignedCharArray> Capture(vtkRenderWindow* window, int mode)
{
  window->SetStereoRender(mode != 0);
  if (mode != 0)
  {
    window->SetStereoType(mode);
  }
  window->Render();
  const int* size = window->GetSize();
  vtkNew<vtkUnsignedCharArray> pixels;
  if (!window->GetPixelData(0, 0, size[0] - 1, size[1] - 1, 0, pixels))
  {
    std::cerr << "Could not capture stereo mode " << mode << '\n';
    pixels->Reset();
  }
  return pixels;
}

inline bool Equal(vtkUnsignedCharArray* actual, vtkUnsignedCharArray* expected, const int size[2],
  int mode, bool report = true)
{
  if (actual->GetNumberOfValues() != 3 * size[0] * size[1] ||
    actual->GetNumberOfValues() != expected->GetNumberOfValues())
  {
    std::cerr << "Unexpected image size for mode " << mode << '\n';
    return false;
  }
  for (vtkIdType i = 0; i < actual->GetNumberOfValues(); ++i)
  {
    if (actual->GetValue(i) != expected->GetValue(i))
    {
      if (report)
      {
        std::cerr << "Mode " << mode << " at " << size[0] << 'x' << size[1] << ", pixel ("
                  << (i / 3) % size[0] << ", " << (i / 3) / size[0] << "), channel " << i % 3
                  << ": got " << static_cast<int>(actual->GetValue(i)) << ", expected "
                  << static_cast<int>(expected->GetValue(i)) << '\n';
      }
      return false;
    }
  }
  return true;
}
} // namespace vtkWebGPUStereoTest

#endif
// VTK-HeaderTest-Exclude: vtkWebGPUStereoTestHelpers.h
