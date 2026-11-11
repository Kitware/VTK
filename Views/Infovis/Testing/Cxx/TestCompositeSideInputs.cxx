// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
// Checks that the composite side inputs of vtkComputeHistogram2DOutliers and
// vtkConvertSelectionDomain give the same result for a
// vtkPartitionedDataSetCollection as for a vtkMultiBlockDataSet.

#include "vtkAbstractArray.h"
#include "vtkComputeHistogram2DOutliers.h"
#include "vtkConvertSelectionDomain.h"
#include "vtkDataSet.h"
#include "vtkDataSetAttributes.h"
#include "vtkDoubleArray.h"
#include "vtkMinimalStandardRandomSequence.h"
#include "vtkMultiBlockDataSet.h"
#include "vtkNew.h"
#include "vtkPairwiseExtractHistogram2D.h"
#include "vtkPartitionedDataSetCollection.h"
#include "vtkSelection.h"
#include "vtkSelectionNode.h"
#include "vtkSmartPointer.h"
#include "vtkStringArray.h"
#include "vtkTable.h"

#include <initializer_list>
#include <iostream>
#include <string>

namespace
{
vtkIdType CountOutliers(vtkTable* table, vtkDataObject* histograms)
{
  vtkNew<vtkComputeHistogram2DOutliers> outliers;
  outliers->SetInputData(vtkComputeHistogram2DOutliers::INPUT_TABLE_DATA, table);
  outliers->SetInputData(vtkComputeHistogram2DOutliers::INPUT_HISTOGRAMS_MULTIBLOCK, histograms);
  outliers->SetPreferredNumberOfOutliers(10);
  outliers->Update();
  return outliers->GetOutputTable()->GetNumberOfRows();
}

vtkSmartPointer<vtkStringArray> MakeStrings(
  const char* name, std::initializer_list<const char*> values)
{
  auto array = vtkSmartPointer<vtkStringArray>::New();
  array->SetName(name);
  for (const char* value : values)
  {
    array->InsertNextValue(value);
  }
  return array;
}

std::string ConvertDomain(vtkSelection* selection, vtkDataObject* maps, vtkTable* data)
{
  vtkNew<vtkConvertSelectionDomain> convert;
  convert->SetInputData(0, selection);
  convert->SetInputData(1, maps);
  convert->SetInputData(2, data);
  convert->Update();
  // A vtkSelection input is converted as the current selection, the second output.
  auto converted = vtkSelection::SafeDownCast(convert->GetOutputDataObject(1));
  vtkSelectionNode* node = converted ? converted->GetNode(0) : nullptr;
  vtkAbstractArray* list = node ? node->GetSelectionList() : nullptr;
  return list && list->GetName() && list->GetNumberOfValues() > 0
    ? std::string(list->GetName()) + ":" + list->GetVariantValue(0).ToString()
    : std::string();
}
}

int TestCompositeSideInputs(int, char*[])
{
  // vtkPairwiseExtractHistogram2D outputs its histograms as a vtkPartitionedDataSetCollection.
  vtkNew<vtkTable> table;
  vtkNew<vtkMinimalStandardRandomSequence> random;
  for (const char* name : { "x", "y", "z" })
  {
    vtkNew<vtkDoubleArray> column;
    column->SetName(name);
    for (int row = 0; row < 1000; ++row, random->Next())
    {
      column->InsertNextValue(random->GetValue());
    }
    table->AddColumn(column);
  }
  vtkNew<vtkPairwiseExtractHistogram2D> histograms;
  histograms->SetInputData(table);
  histograms->SetNumberOfBins(10, 10);
  histograms->Update();
  auto histogramsPDC = vtkPartitionedDataSetCollection::SafeDownCast(
    histograms->GetOutputDataObject(vtkPairwiseExtractHistogram2D::HISTOGRAM_IMAGE));
  vtkNew<vtkMultiBlockDataSet> histogramsMB;
  for (unsigned int i = 0; i < histogramsPDC->GetNumberOfPartitionedDataSets(); ++i)
  {
    histogramsMB->SetBlock(i, histogramsPDC->GetPartition(i, 0));
  }
  const vtkIdType outliersPDC = CountOutliers(table, histogramsPDC);
  const vtkIdType outliersMB = CountOutliers(table, histogramsMB);
  if (outliersPDC == 0 || outliersPDC != outliersMB)
  {
    std::cerr << "Outliers: " << outliersPDC << " from the PDC, " << outliersMB
              << " from the MB.\n";
    return EXIT_FAILURE;
  }

  // The selection of "b" in the "from" domain becomes "B" in the "to" domain of the data.
  vtkNew<vtkTable> map;
  map->AddColumn(MakeStrings("from", { "a", "b", "c" }));
  map->AddColumn(MakeStrings("to", { "A", "B", "C" }));
  vtkNew<vtkTable> data;
  data->GetRowData()->SetPedigreeIds(MakeStrings("to", { "A", "B", "C" }));
  vtkNew<vtkSelectionNode> node;
  node->SetContentType(vtkSelectionNode::PEDIGREEIDS);
  node->SetSelectionList(MakeStrings("from", { "b" }));
  vtkNew<vtkSelection> selection;
  selection->AddNode(node);

  vtkNew<vtkPartitionedDataSetCollection> mapsPDC;
  mapsPDC->SetPartition(0, 0, map);
  vtkNew<vtkMultiBlockDataSet> mapsMB;
  mapsMB->SetBlock(0, map);
  const std::string convertedPDC = ConvertDomain(selection, mapsPDC, data);
  const std::string convertedMB = ConvertDomain(selection, mapsMB, data);
  if (convertedPDC != "to:B" || convertedPDC != convertedMB)
  {
    std::cerr << "Converted selection: " << convertedPDC << " from the PDC, " << convertedMB
              << " from the MB.\n";
    return EXIT_FAILURE;
  }
  return EXIT_SUCCESS;
}
