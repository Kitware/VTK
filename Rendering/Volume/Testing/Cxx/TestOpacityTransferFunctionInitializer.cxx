// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "vtkDataArray.h"
#include "vtkExtractHistogram.h"
#include "vtkImageData.h"
#include "vtkNew.h"
#include "vtkNrrdReader.h"
#include "vtkOpacityTransferFunctionInitializer.h"
#include "vtkPiecewiseFunction.h"
#include "vtkPointData.h"
#include "vtkTable.h"
#include "vtkTestUtilities.h"

#include <cmath>
#include <cstdlib>
#include <iostream>
#include <vector>

namespace
{
// The tents that Create1D should find in the tooth dataset for one pair of settings.
struct ExpectedTents
{
  bool LogScaleHistogram;
  bool UseSecondDerivative;
  std::vector<int> BinIndices;
  std::vector<double> ApexOpacities;
};

bool CheckTents(vtkPiecewiseFunction* opacity, vtkDataArray* binCenters,
  const std::vector<int>& bins, const std::vector<double>& apexOpacities)
{
  if (!opacity || opacity->GetSize() != static_cast<int>(bins.size()))
  {
    std::cerr << "Expected " << bins.size() << " points, got " << (opacity ? opacity->GetSize() : 0)
              << '\n';
    return false;
  }
  bool success = true;
  for (int i = 0; i < opacity->GetSize(); ++i)
  {
    double node[4];
    opacity->GetNodeValue(i, node);
    const double x = binCenters->GetComponent(bins[i], 0);
    const double y = i % 2 == 0 ? 0.0 : apexOpacities[i / 2];
    if (std::abs(node[0] - x) > 1e-6 || std::abs(node[1] - y) > 1e-5 * y)
    {
      std::cerr << "Expected point " << i << " at (" << x << ", " << y << "), got (" << node[0]
                << ", " << node[1] << ")\n";
      success = false;
    }
  }
  return success;
}
}

int TestOpacityTransferFunctionInitializer(int argc, char* argv[])
{
  char* fname = vtkTestUtilities::ExpandDataFileName(argc, argv, "Data/tooth.nhdr");
  vtkNew<vtkNrrdReader> reader;
  reader->SetFileName(fname);
  reader->Update();
  delete[] fname;

  vtkNew<vtkExtractHistogram> histogram;
  histogram->SetInputConnection(reader->GetOutputPort());
  histogram->SetInputArrayToProcess(0, 0, 0, vtkDataObject::FIELD_ASSOCIATION_POINTS,
    reader->GetOutput()->GetPointData()->GetScalars()->GetName());
  histogram->SetBinCount(128);
  histogram->Update();

  vtkTable* table = histogram->GetOutput();
  auto* binCounts =
    vtkDataArray::SafeDownCast(table->GetColumnByName(histogram->GetBinValuesArrayName()));
  auto* binCenters =
    vtkDataArray::SafeDownCast(table->GetColumnByName(histogram->GetBinExtentsArrayName()));

  // Computed from the raw file with a separate implementation.
  const std::vector<ExpectedTents> expectedTents = {
    { true, true, { 0, 2, 6, 11, 17, 27, 33, 39, 48, 52, 73, 81, 88, 93, 109, 116, 122, 125, 127 },
      { 0.476373, 0.398152, 0.346593, 0.0136478, 0.134501, 0.0565675, 0.217538, 0.174794,
        0.303937 } },
    { true, false, { 0, 6, 14, 17, 20, 33, 42, 47, 61, 72, 80, 87, 100, 109, 115, 121, 127 },
      { 0.439586, 0.397195, 0.175377, 0.06374, 0.104214, 0.132191, 0.198218, 0.240951 } },
    { false, true, { 0, 2, 6, 10, 15, 28, 33, 39, 46, 50, 75, 81, 88, 92, 111, 117, 122, 125, 127 },
      { 0.996092, 0.994386, 0.773854, 0, 0.765176, 0.79279, 0.939031, 0.931239, 0.954691 } },
    { false, false, { 0, 5, 12, 15, 17, 32, 39, 45, 61, 74, 81, 87, 101, 110, 117, 122, 127 },
      { 0.995429, 0.99462, 0.444854, 0.374973, 0.856636, 0.863052, 0.951695, 0.944598 } },
  };
  bool success = true;
  for (const auto& expected : expectedTents)
  {
    vtkNew<vtkOpacityTransferFunctionInitializer> initializer;
    initializer->SetLogScaleHistogram(expected.LogScaleHistogram);
    initializer->SetUseSecondDerivative(expected.UseSecondDerivative);
    if (!CheckTents(initializer->Create1D(binCounts, binCenters), binCenters, expected.BinIndices,
          expected.ApexOpacities))
    {
      std::cerr << "Wrong tents with LogScaleHistogram " << expected.LogScaleHistogram
                << ", UseSecondDerivative " << expected.UseSecondDerivative << '\n';
      success = false;
    }
  }
  return success ? EXIT_SUCCESS : EXIT_FAILURE;
}
