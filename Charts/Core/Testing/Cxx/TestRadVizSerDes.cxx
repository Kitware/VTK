// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * Check that vtkPlotRadViz and vtkChartRadViz can be saved and restored:
 * a plot with a table input is saved without errors and restored with its
 * input, visibility, labels and array selection (the active scalars by
 * default), and a restored chart has the saved plot and does not save the
 * plot visibility again.
 */

#include "vtkChartRadViz.h"
#include "vtkContextMapper2D.h"
#include "vtkDataSetAttributes.h"
#include "vtkDoubleArray.h"
#include "vtkInformation.h"
#include "vtkNew.h"
#include "vtkPlotRadViz.h"
#include "vtkSmartPointer.h"
#include "vtkStringArray.h"
#include "vtkTable.h"
#include "vtkTestSerDesSession.h"

#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

namespace
{
#define CHECK(condition)                                                                           \
  if (!(condition))                                                                                \
  {                                                                                                \
    std::cerr << "Line " << __LINE__ << ": check failed: " #condition << std::endl;                \
    return false;                                                                                  \
  }

using Names = std::vector<std::string>;

vtkSmartPointer<vtkTable> MakeTable()
{
  auto table = vtkSmartPointer<vtkTable>::New();
  for (const char* name : { "a", "b", "c", "d" })
  {
    vtkNew<vtkDoubleArray> column;
    column->SetName(name);
    column->SetNumberOfTuples(3);
    column->Fill(1.0);
    table->AddColumn(column);
  }
  return table;
}

Names ToNames(vtkStringArray* array)
{
  Names names;
  for (vtkIdType i = 0; array && i < array->GetNumberOfValues(); ++i)
  {
    names.push_back(array->GetValue(i));
  }
  return names;
}

bool TestPlot()
{
  // no labels set
  vtkNew<vtkPlotRadViz> plot;
  plot->SetInputData(MakeTable());
  plot->SetVariableVisibility("b", false);
  auto restored = vtkTestSerDesSession().Send(plot.Get());
  CHECK(restored);
  CHECK(restored->GetInput() && restored->GetInput()->GetNumberOfColumns() == 4);
  CHECK(ToNames(restored->GetVisibleVariables()) == Names({ "a", "c", "d" }));
  CHECK(restored->GetLabels() == nullptr);
  // the active scalars, which have no name
  vtkInformation* arrayInfo = restored->GetData()->GetInputArrayInformation(0);
  CHECK(!arrayInfo->Has(vtkDataObject::FIELD_NAME()));
  CHECK(arrayInfo->Get(vtkDataObject::FIELD_ATTRIBUTE_TYPE()) == vtkDataSetAttributes::SCALARS);
  CHECK(arrayInfo->Get(vtkDataObject::FIELD_ASSOCIATION()) ==
    vtkDataObject::FIELD_ASSOCIATION_POINTS_THEN_CELLS);

  // the visibility is restored as set, not as the visible variables of the
  // input: a plot without input shows the variables of a later input, and
  // a visibility set by index can still be changed by index
  vtkNew<vtkPlotRadViz> noInput;
  restored = vtkTestSerDesSession().Send(noInput.Get());
  CHECK(restored);
  restored->SetInputData(MakeTable());
  CHECK(ToNames(restored->GetVisibleVariables()) == Names({ "a", "b", "c", "d" }));
  vtkNew<vtkPlotRadViz> byIndex;
  byIndex->SetInputData(MakeTable());
  byIndex->SetVariableVisibility(1, false);
  restored = vtkTestSerDesSession().Send(byIndex.Get());
  CHECK(restored);
  restored->SetVariableVisibility(2, false);
  CHECK(ToNames(restored->GetVisibleVariables()) == Names({ "a", "d" }));

  // labels set
  vtkNew<vtkStringArray> labels;
  for (const char* label : { "A", "B", "C", "D" })
  {
    labels->InsertNextValue(label);
  }
  plot->SetLabels(labels);
  restored = vtkTestSerDesSession().Send(plot.Get());
  CHECK(restored);
  CHECK(ToNames(restored->GetLabels()) == Names({ "A", "B", "C", "D" }));

  // an array selected by name
  plot->SetInputArray(0, "values");
  restored = vtkTestSerDesSession().Send(plot.Get());
  CHECK(restored);
  arrayInfo = restored->GetData()->GetInputArrayInformation(0);
  CHECK(arrayInfo->Get(vtkDataObject::FIELD_NAME()) == std::string("values"));
  CHECK(arrayInfo->Get(vtkDataObject::FIELD_ASSOCIATION()) ==
    vtkDataObject::FIELD_ASSOCIATION_POINTS_THEN_CELLS);
  return true;
}

bool TestChart()
{
  vtkNew<vtkChartRadViz> chart;
  vtkPlot* plot = chart->AddPlot(0);
  plot->SetLabel("saved");
  vtkTestSerDesSession session;
  auto restored = session.Send(chart.Get());
  CHECK(restored);
  // the plot saves its visibility, the chart does not save it again
  CHECK(!session.GetState(chart).contains("VisibleVariables"));
  CHECK(restored->GetNumberOfPlots() == 1);
  // the saved plot is restored, not the plot a new chart starts with
  auto* restoredPlot = vtkPlotRadViz::SafeDownCast(restored->GetPlot(0));
  CHECK(restoredPlot && ToNames(restoredPlot->GetLabels()) == Names({ "saved" }));
  CHECK(restored->GetNumberOfItems() == 1);
  return true;
}
}

int TestRadVizSerDes(int, char*[])
{
  if (!TestPlot())
  {
    std::cerr << "Plot failed" << std::endl;
    return EXIT_FAILURE;
  }
  if (!TestChart())
  {
    std::cerr << "Chart failed" << std::endl;
    return EXIT_FAILURE;
  }
  return EXIT_SUCCESS;
}
