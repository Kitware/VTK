// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

// Verifies that vtkExtractHistogram2D counts the rows of a table into the right bins, with a row
// mask and custom extents, on the sequential and threaded SMP backends.

#include "vtkDataArray.h"
#include "vtkExtractHistogram2D.h"
#include "vtkFloatArray.h"
#include "vtkImageData.h"
#include "vtkNew.h"
#include "vtkPointData.h"
#include "vtkSMPTools.h"
#include "vtkTable.h"
#include "vtkUnsignedCharArray.h"

#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <random>
#include <vector>

namespace
{
constexpr vtkIdType NumberOfRows = 100000;
constexpr int BinsX = 8;
constexpr int BinsY = 4;
constexpr int BinWidth = 10;
}

int TestExtractHistogram2D(int, char*[])
{
  vtkNew<vtkUnsignedCharArray> x;
  x->SetName("x");
  x->SetNumberOfValues(NumberOfRows);
  vtkNew<vtkFloatArray> y;
  y->SetName("y");
  y->SetNumberOfValues(NumberOfRows);
  vtkNew<vtkUnsignedCharArray> mask;
  mask->SetNumberOfValues(NumberOfRows);

  // Choose the bin of each row first, then place its values at the center of that bin.
  std::vector<vtkIdType> expected(BinsX * BinsY, 0);
  std::mt19937 generator(0);
  for (vtkIdType row = 0; row < NumberOfRows; ++row)
  {
    int binX = static_cast<int>(generator() % (BinsX + 1)); // BinsX is outside the extents
    const int binY = static_cast<int>(generator() % BinsY);
    const bool keep = generator() % 4 != 0;
    x->SetValue(row, static_cast<unsigned char>(binX * BinWidth + BinWidth / 2));
    y->SetValue(row, static_cast<float>(binY * BinWidth + BinWidth / 2));
    if (row % 100 == 0)
    {
      // The upper end of the extents belongs to the last bin.
      binX = BinsX - 1;
      x->SetValue(row, BinsX * BinWidth);
    }
    mask->SetValue(row, keep ? 1 : 0);
    if (keep && binX < BinsX)
    {
      ++expected[binX + BinsX * binY];
    }
  }
  const vtkIdType expectedMaximum = *std::max_element(expected.begin(), expected.end());

  vtkNew<vtkTable> table;
  table->AddColumn(x);
  table->AddColumn(y);

  bool success = true;
  for (const char* backend : { "Sequential", "STDThread" })
  {
    if (!vtkSMPTools::SetBackend(backend))
    {
      continue; // not enabled in this build
    }
    vtkSMPTools::Initialize(4);

    vtkNew<vtkExtractHistogram2D> filter;
    filter->SetInputData(table);
    filter->AddColumnPair("x", "y");
    filter->SetNumberOfBins(BinsX, BinsY);
    filter->SetCustomHistogramExtents(0, BinsX * BinWidth, 0, BinsY * BinWidth);
    filter->UseCustomHistogramExtentsOn();
    filter->SetRowMask(mask);
    filter->Update();

    vtkDataArray* histogram = filter->GetOutputHistogramImage()->GetPointData()->GetScalars();
    if (!histogram || histogram->GetNumberOfTuples() != BinsX * BinsY)
    {
      std::cerr << backend << ": the histogram is missing or has the wrong size\n";
      success = false;
      continue;
    }
    for (int bin = 0; bin < BinsX * BinsY; ++bin)
    {
      if (histogram->GetComponent(bin, 0) != expected[bin])
      {
        std::cerr << backend << ": bin " << bin << " has " << histogram->GetComponent(bin, 0)
                  << " rows, expected " << expected[bin] << "\n";
        success = false;
      }
    }
    if (filter->GetMaximumBinCount() != expectedMaximum)
    {
      std::cerr << backend << ": maximum bin count is " << filter->GetMaximumBinCount()
                << ", expected " << expectedMaximum << "\n";
      success = false;
    }
  }
  return success ? EXIT_SUCCESS : EXIT_FAILURE;
}
