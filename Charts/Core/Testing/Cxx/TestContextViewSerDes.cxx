// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * Check that a restored vtkContextView renders the chart of the original.
 */

#include "vtkChartXY.h"
#include "vtkColor.h"
#include "vtkContextScene.h"
#include "vtkContextView.h"
#include "vtkFloatArray.h"
#include "vtkNamedColors.h"
#include "vtkNew.h"
#include "vtkPlotPoints.h"
#include "vtkRegressionTestImage.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkTable.h"
#include "vtkTestSerDesSession.h"

#include <cmath>
#include <cstdlib>
#include <iostream>

int TestContextViewSerDes(int argc, char* argv[])
{
  const int numberOfPoints = 40;
  vtkNew<vtkTable> table;
  // the legend of the baseline has the names in this order, although the first column is x
  for (const char* name : { "Cosine", "Sine", "X Axis", "Sine-Cosine" })
  {
    vtkNew<vtkFloatArray> column;
    column->SetName(name);
    table->AddColumn(column);
  }
  table->SetNumberOfRows(numberOfPoints);
  for (int i = 0; i < numberOfPoints; ++i)
  {
    const double x = i * 7.5 / (numberOfPoints - 1);
    table->SetValue(i, 0, x);
    table->SetValue(i, 1, std::cos(x));
    table->SetValue(i, 2, std::sin(x));
    table->SetValue(i, 3, std::sin(x) - std::cos(x));
  }

  vtkNew<vtkNamedColors> colors;
  vtkNew<vtkContextView> view;
  view->GetRenderer()->SetBackground(colors->GetColor3d("SlateGray").GetData());
  view->GetRenderWindow()->SetSize(400, 300);
  view->GetRenderWindow()->SetMultiSamples(0);
  vtkNew<vtkChartXY> chart;
  chart->SetShowLegend(true);
  view->GetScene()->AddItem(chart);
  const int markers[3] = { vtkPlotPoints::CROSS, vtkPlotPoints::PLUS, vtkPlotPoints::CIRCLE };
  for (int i = 0; i < 3; ++i)
  {
    auto* points = vtkPlotPoints::SafeDownCast(chart->AddPlot(vtkChart::POINTS));
    points->SetInputData(table, 0, i + 1);
    points->SetColor(0, 0, i == 2 ? 255 : 0, 255);
    points->SetWidth(1.0);
    points->SetMarkerStyle(markers[i]);
  }
  view->GetRenderWindow()->Render();
  // Detach the interactor from the window itself: vtkContextView::SetInteractor(nullptr) puts a
  // vtkGenericRenderWindowInteractor there, which the client rebuilds as the test driver's
  // vtkTestingInteractor (no deserializer) when VTK is built without X.
  view->GetRenderWindow()->SetInteractor(nullptr);

  auto received = vtkTestSerDesSession().Send(view.Get());
  if (!received)
  {
    std::cerr << "The round trip failed" << std::endl;
    return EXIT_FAILURE;
  }
  received->GetRenderWindow()->Render();
  return vtkRegressionTestImage(received->GetRenderWindow()) ? EXIT_SUCCESS : EXIT_FAILURE;
}
