// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

// Checks that vtkWebGPUPolyDataMapper2D widens lines perpendicular to their direction: a line
// must cover about (length x width) pixels whichever way it points.

#include "vtkActor2D.h"
#include "vtkCellArray.h"
#include "vtkLogger.h"
#include "vtkMath.h"
#include "vtkNew.h"
#include "vtkPoints.h"
#include "vtkPolyData.h"
#include "vtkPolyDataMapper2D.h"
#include "vtkProperty2D.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkUnsignedCharArray.h"

#include <cmath>
#include <cstdlib>

int TestWebGPUPolyDataMapper2DLines(int, char*[])
{
  constexpr int windowSize = 120;
  constexpr double center = 60.25; // Keeps edges away from pixel centers.
  constexpr double lineLength = 80.;

  vtkNew<vtkRenderWindow> renderWindow;
  renderWindow->SetSize(windowSize, windowSize);
  renderWindow->SetMultiSamples(0);
  renderWindow->SetOffScreenRendering(true);
  vtkNew<vtkRenderer> renderer;
  renderer->SetBackground(0., 0., 0.);
  renderWindow->AddRenderer(renderer);

  vtkNew<vtkPoints> points;
  points->SetNumberOfPoints(2);
  vtkNew<vtkCellArray> lines;
  lines->InsertNextCell({ 0, 1 });
  vtkNew<vtkPolyData> polyData;
  polyData->SetPoints(points);
  polyData->SetLines(lines);

  vtkNew<vtkPolyDataMapper2D> mapper;
  mapper->SetInputData(polyData);
  vtkNew<vtkActor2D> actor;
  actor->SetMapper(mapper);
  actor->GetProperty()->SetColor(1., 1., 1.);
  renderer->AddViewProp(actor);

  // Render a line of the given length and direction, and return the number of pixels it covers.
  auto countLinePixels = [&](double length, double degrees, float width) -> int
  {
    const double angle = vtkMath::RadiansFromDegrees(degrees);
    const double dx = 0.5 * length * std::cos(angle);
    const double dy = 0.5 * length * std::sin(angle);
    points->SetPoint(0, center - dx, center - dy, 0.);
    points->SetPoint(1, center + dx, center + dy, 0.);
    points->Modified();
    polyData->Modified();
    actor->GetProperty()->SetLineWidth(width);
    renderWindow->Render();

    vtkNew<vtkUnsignedCharArray> pixels;
    renderWindow->GetPixelData(0, 0, windowSize - 1, windowSize - 1, /*front=*/1, pixels);
    int count = 0;
    for (vtkIdType i = 0; i < pixels->GetNumberOfTuples(); ++i)
    {
      count += pixels->GetTypedComponent(i, 0) > 127 ? 1 : 0;
    }
    return count;
  };

  bool success = true;
  for (const float width : { 1.f, 6.f })
  {
    const double expected = lineLength * width;
    // A thin diagonal line covers one or two pixels in each column, depending on where it falls
    // between the pixel centers, so its count varies more.
    const double tolerance = (width > 1.f ? 0.1 : 0.5) * expected;
    for (const double degrees : { 0., 20., 45., 70., 90., 110., 135., 160., 180., 270. })
    {
      const int count = countLinePixels(lineLength, degrees, width);
      if (std::abs(count - expected) > tolerance)
      {
        vtkLog(ERROR,
          "A line of width " << width << " at " << degrees << " degrees covers " << count
                             << " pixels, expected about " << expected);
        success = false;
      }
    }
  }

  // A segment without a length has no direction, which must not disturb later lines.
  countLinePixels(0., 0., 6.f);
  if (countLinePixels(lineLength, 90., 6.f) == 0)
  {
    vtkLog(ERROR, "No line is drawn after a segment without a length.");
    success = false;
  }

  return success ? EXIT_SUCCESS : EXIT_FAILURE;
}
