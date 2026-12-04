// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

// This test creates a sphere that sits just beyond the near plane, closer than
// twice the near distance, where a frustum fixed to [-1, 1] would be clipped by
// a [0, 1] consumer and its depth would be misread.

#include "vtkActor.h"
#include "vtkCamera.h"
#include "vtkNew.h"
#include "vtkPolyDataMapper.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkSphereSource.h"
#include "vtkUnsignedCharArray.h"
#include "vtkWorldPointPicker.h"

#include <cmath>
#include <cstdlib>
#include <iostream>

namespace
{
bool CheckNear(const char* what, double actual, double expected, double tolerance)
{
  if (std::abs(actual - expected) > tolerance)
  {
    std::cerr << what << ": got " << actual << ", expected " << expected << '\n';
    return false;
  }
  return true;
}
}

int TestOffAxisDepthRange(int, char*[])
{
  constexpr double nearPlane = 1.0;
  constexpr double farPlane = 100.0;
  constexpr double sphereFront = 1.25; // inside [near, 2 * near]

  // The eye is offset from the screen center, so the frustum is asymmetric.
  // The sphere sits directly in front of the eye.
  double eye[3] = { 0.5, 0.3, 0.0 };

  vtkNew<vtkSphereSource> sphere;
  sphere->SetCenter(eye[0], eye[1], -1.5);
  sphere->SetRadius(0.25);
  sphere->SetThetaResolution(64);
  sphere->SetPhiResolution(64);
  vtkNew<vtkPolyDataMapper> mapper;
  mapper->SetInputConnection(sphere->GetOutputPort());
  vtkNew<vtkActor> actor;
  actor->SetMapper(mapper);

  vtkNew<vtkRenderer> renderer;
  renderer->AddActor(actor);
  renderer->SetBackground(0.0, 0.0, 0.0);

  // A 2x2 screen centered on the z axis, one unit in front of the eye.
  double bottomLeft[3] = { -1.0, -1.0, -1.0 };
  double bottomRight[3] = { 1.0, -1.0, -1.0 };
  double topRight[3] = { 1.0, 1.0, -1.0 };
  vtkCamera* camera = renderer->GetActiveCamera();
  camera->SetScreenBottomLeft(bottomLeft);
  camera->SetScreenBottomRight(bottomRight);
  camera->SetScreenTopRight(topRight);
  camera->SetUseOffAxisProjection(true);
  camera->SetEyePosition(eye);
  camera->SetClippingRange(nearPlane, farPlane);

  vtkNew<vtkRenderWindow> window;
  window->AddRenderer(renderer);
  window->SetSize(200, 200);
  window->Render();

  bool passed = true;
  double range[2];
  camera->GetClippingRange(range);
  passed &= CheckNear("near clipping plane", range[0], nearPlane, 1e-12);
  passed &= CheckNear("far clipping plane", range[1], farPlane, 1e-12);

  // First, check that world to display conversion maps the near and far
  // planes to depth 0 and 1.
  renderer->SetWorldPoint(eye[0], eye[1], -nearPlane, 1.0);
  renderer->WorldToDisplay();
  passed &= CheckNear("display depth of the near plane", renderer->GetDisplayPoint()[2], 0.0, 1e-6);
  renderer->SetWorldPoint(eye[0], eye[1], -farPlane, 1.0);
  renderer->WorldToDisplay();
  passed &= CheckNear("display depth of the far plane", renderer->GetDisplayPoint()[2], 1.0, 1e-6);

  // The sphere should be drawn where the line from the eye through its center
  // crosses the screen. That point is directly in front of the eye, at (0.5, 0.3)
  // on a screen spanning [-1, 1], so it falls off the window center.
  const int* size = window->GetSize();
  const int sx = static_cast<int>((eye[0] + 1.0) / 2.0 * size[0]);
  const int sy = static_cast<int>((eye[1] + 1.0) / 2.0 * size[1]);
  auto isBlack = [&](int x, int y)
  {
    vtkNew<vtkUnsignedCharArray> pixel;
    window->GetPixelData(x, y, x, y, 0, pixel);
    return pixel->GetNumberOfValues() < 3 ||
      pixel->GetValue(0) + pixel->GetValue(1) + pixel->GetValue(2) == 0;
  };
  if (isBlack(sx, sy))
  {
    std::cerr << "The sphere near the near plane was clipped or misplaced.\n";
    passed = false;
  }
  if (!isBlack(size[0] / 2, size[1] / 2))
  {
    std::cerr << "The window center should be background; the frustum is not off-axis.\n";
    passed = false;
  }

  // Finally, check that depth-buffer picking recovers the sphere's front surface.
  vtkNew<vtkWorldPointPicker> worldPicker;
  worldPicker->Pick(sx, sy, 0.0, renderer);
  passed &=
    CheckNear("vtkWorldPointPicker depth", -worldPicker->GetPickPosition()[2], sphereFront, 0.02);

  return passed ? EXIT_SUCCESS : EXIT_FAILURE;
}
