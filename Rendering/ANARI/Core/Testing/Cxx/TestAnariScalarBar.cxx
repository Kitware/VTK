// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "vtkActor.h"
#include "vtkAnariTestUtilities.h"
#include "vtkCoordinate.h"
#include "vtkElevationFilter.h"
#include "vtkLogger.h"
#include "vtkLookupTable.h"
#include "vtkNew.h"
#include "vtkPolyDataMapper.h"
#include "vtkRegressionTestImage.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkScalarBarActor.h"
#include "vtkSphereSource.h"
#include "vtkTesting.h"
#include "vtkTextProperty.h"
#include "vtkUnsignedCharArray.h"

#include <algorithm>
#include <cstdlib>

/**
 * A scalar bar added to the scene shows up in pixels read back from the
 * pure-ANARI render window, in both RGB and RGBA readback.
 */
int TestAnariScalarBar(int argc, char* argv[])
{
  bool useDebugDevice = false;
  for (int i = 0; i < argc; i++)
  {
    if (!strcmp(argv[i], "--trace"))
    {
      useDebugDevice = true;
    }
  }

  vtkNew<vtkSphereSource> sphere;
  sphere->SetThetaResolution(48);
  sphere->SetPhiResolution(48);

  vtkNew<vtkElevationFilter> elevation;
  elevation->SetInputConnection(sphere->GetOutputPort());
  elevation->SetLowPoint(0, -0.5, 0);
  elevation->SetHighPoint(0, 0.5, 0);
  elevation->SetScalarRange(0, 100);

  vtkNew<vtkLookupTable> lut;
  lut->SetTableRange(0, 100);
  lut->SetNumberOfTableValues(16);
  lut->Build();

  vtkNew<vtkPolyDataMapper> mapper;
  mapper->SetInputConnection(elevation->GetOutputPort());
  mapper->SetLookupTable(lut);
  mapper->SetScalarRange(0, 100);

  vtkNew<vtkActor> actor;
  actor->SetMapper(mapper);

  vtkNew<vtkScalarBarActor> scalarBar;
  scalarBar->SetLookupTable(lut);
  scalarBar->SetTitle("Elevation");
  scalarBar->SetNumberOfLabels(5);

  const double background[3] = { 0.1, 0.1, 0.2 };
  vtkNew<vtkRenderer> renderer;
  renderer->AddActor(actor);
  renderer->AddViewProp(scalarBar);
  renderer->SetBackground(background);

  vtkNew<vtkRenderWindow> renderWindow;
  renderWindow->SetSize(400, 400);
  renderWindow->AddRenderer(renderer);

  vtkAnariTestUtilities::SetParameterDefaults(renderWindow, useDebugDevice, "TestAnariScalarBar");

  renderWindow->Render();

  const int* size = renderWindow->GetSize();
  const int width = size[0];
  const int height = size[1];
  vtkNew<vtkUnsignedCharArray> rgba;
  vtkNew<vtkUnsignedCharArray> rgb;
  renderWindow->GetRGBACharPixelData(0, 0, width - 1, height - 1, 1, rgba);
  renderWindow->GetPixelData(0, 0, width - 1, height - 1, 1, rgb);

  // The scalar bar's default placement is on the right, away from the sphere:
  // much of its region must not be background.
  const int* lower = scalarBar->GetPositionCoordinate()->GetComputedDisplayValue(renderer);
  const int* upper = scalarBar->GetPosition2Coordinate()->GetComputedDisplayValue(renderer);
  const int x0 = std::max(lower[0], 0), y0 = std::max(lower[1], 0);
  const int x1 = std::min(upper[0], width), y1 = std::min(upper[1], height);
  int overlayPixels = 0, regionPixels = 0;
  for (int y = y0; y < y1; ++y)
  {
    for (int x = x0; x < x1; ++x)
    {
      ++regionPixels;
      const unsigned char* p = rgba->GetPointer((y * width + x) * 4);
      for (int c = 0; c < 3; ++c)
      {
        if (std::abs(int(p[c]) - int(background[c] * 255.0 + 0.5)) > 3)
        {
          ++overlayPixels;
          break;
        }
      }
    }
  }
  if (regionPixels == 0 || overlayPixels < regionPixels / 4)
  {
    vtkLogF(ERROR, "Scalar bar missing: %d of %d pixels in its region differ from background",
      overlayPixels, regionPixels);
    return EXIT_FAILURE;
  }

  for (int i = 0; i < width * height; ++i)
  {
    for (int c = 0; c < 3; ++c)
    {
      if (rgb->GetValue(i * 3 + c) != rgba->GetValue(i * 4 + c))
      {
        vtkLogF(ERROR, "RGB and RGBA readback differ at pixel %d", i);
        return EXIT_FAILURE;
      }
    }
  }

  int result = vtkRegressionTestImage(renderWindow);
  return result == vtkTesting::PASSED ? EXIT_SUCCESS : EXIT_FAILURE;
}
