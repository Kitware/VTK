// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "vtkOpacityTransferFunctionInitializer.h"
#include "vtkDataArray.h"
#include "vtkDataArrayRange.h"
#include "vtkDoubleArray.h"
#include "vtkImplicitArray.h"
#include "vtkObjectFactory.h"
#include "vtkPiecewiseFunction.h"
#include "vtkSmartPointer.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <ostream>
#include <vector>

VTK_ABI_NAMESPACE_BEGIN

namespace
{
void Log1P(vtkDoubleArray* input, vtkDoubleArray* output)
{
  auto inputRange = vtk::DataArrayValueRange(input);
  auto outputRange = vtk::DataArrayValueRange(output);
  std::transform(inputRange.begin(), inputRange.end(), outputRange.begin(),
    [](double count) { return std::log1p(count); });
}

// Reflects a 1-D range about its edge excluding the edge itself.
template <typename RangeT>
struct ReflectPadBackend
{
  RangeT Input;
  std::ptrdiff_t PaddingSize;

  ReflectPadBackend(RangeT input, std::ptrdiff_t paddingSize)
    : Input(input)
    , PaddingSize(paddingSize)
  {
  }

  double operator()(vtkIdType j) const
  {
    const auto lastIdx = static_cast<std::ptrdiff_t>(this->Input.size()) - 1;
    if (lastIdx == 0)
    {
      return static_cast<double>(this->Input[0]);
    }
    auto i = static_cast<std::ptrdiff_t>(j) - this->PaddingSize;
    do
    {
      if (i < 0)
      {
        i = -i;
      }
      else if (i > lastIdx)
      {
        i = 2 * lastIdx - i;
      }
    } while (i < 0 || i > lastIdx); // repeat reflections until i is in range
    return static_cast<double>(this->Input[i]);
  }
};

void SmoothBinCounts(vtkDoubleArray* input, vtkDoubleArray* output, double sigma)
{
  const auto r = static_cast<int>(std::ceil(3.0 * sigma));
  // sigma=3 -> r=9 -> Kernel has 2*9+1 entries.
  // -9, -8, -7, -6, -5, -4, -3, -2, -1, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9
  std::vector<double> Kernel(2 * r + 1, 0.0);
  double KSum = 0.0;
  const auto halfDivSigmaSq = -0.5 / (sigma * sigma);
  for (std::int32_t i = 0; i < static_cast<std::int32_t>(Kernel.size()); ++i)
  {
    // the 1/(sigma*sqrt(2pi)) factor balances out when dividing by KSum
    // so no need to include it in exp here.
    Kernel[i] = std::exp(halfDivSigmaSq * (i - r) * (i - r));
    KSum += Kernel[i];
  }
  for (std::size_t i = 0; i < Kernel.size(); ++i)
  {
    Kernel[i] /= KSum;
  }

  auto inputRange = vtk::DataArrayValueRange(input);

  auto y = vtk::DataArrayValueRange(output);
  const auto& v = Kernel;

  const auto inputSize = static_cast<std::size_t>(inputRange.size());
  const auto M = v.size();
  const std::size_t paddingSize = (M - 1) / 2;

  using BackendT = ReflectPadBackend<decltype(inputRange)>;
  vtkNew<vtkImplicitArray<BackendT>> paddedArray;
  paddedArray->ConstructBackend(inputRange, static_cast<std::ptrdiff_t>(paddingSize));
  paddedArray->SetNumberOfComponents(1);
  paddedArray->SetNumberOfTuples(static_cast<vtkIdType>(inputSize + 2 * paddingSize));
  auto a = vtk::DataArrayValueRange<1>(paddedArray.Get());

  for (std::size_t n = 0; n < inputSize; ++n)
  {
    y[n] = 0.0;
    // y[n] = summation of `a[n+m] * v[M - 1 - m]` over m = 0 to m = M - 1:
    for (std::size_t m = 0; m < M; ++m)
    {
      y[n] += a[n + m] * v[M - 1 - m];
    }
  }
}

// central difference which is one-sided at the ends
vtkSmartPointer<vtkDoubleArray> Differentiate(vtkDoubleArray* in)
{
  auto out = vtkSmartPointer<vtkDoubleArray>::New();
  out->SetNumberOfComponents(1);
  out->SetNumberOfTuples(in->GetNumberOfTuples());
  auto f = vtk::DataArrayValueRange(in);
  auto df = vtk::DataArrayValueRange(out);
  const vtkIdType lastBin = f.size() - 1;
  if (lastBin == 0)
  {
    df[0] = 0.0;
    return out;
  }
  for (vtkIdType i = 0; i <= lastBin; ++i)
  {
    if (i == 0)
    {
      df[i] = f[i + 1] - f[i];
    }
    else if (i == lastBin)
    {
      df[i] = f[i] - f[i - 1];
    }
    else
    {
      df[i] = 0.5 * (f[i + 1] - f[i - 1]);
    }
  }
  return out;
}
}

vtkStandardNewMacro(vtkOpacityTransferFunctionInitializer);

vtkOpacityTransferFunctionInitializer::vtkOpacityTransferFunctionInitializer() = default;

vtkOpacityTransferFunctionInitializer::~vtkOpacityTransferFunctionInitializer() = default;

void vtkOpacityTransferFunctionInitializer::PrintSelf(ostream& os, vtkIndent indent)
{
  this->Superclass::PrintSelf(os, indent);
  os << indent << "LogScaleHistogram: " << (this->LogScaleHistogram ? "on" : "off") << '\n';
  os << indent << "SmoothingWidth: " << this->SmoothingWidth << '\n';
  os << indent << "UseSecondDerivative: " << (this->UseSecondDerivative ? "on" : "off") << '\n';
}

vtkSmartPointer<vtkPiecewiseFunction> vtkOpacityTransferFunctionInitializer::Create1D(
  vtkDataArray* binCounts, vtkDataArray* binCenters, vtkDataArray* h, vtkDataArray* smoothed,
  vtkDataArray* slope)
{
  // binCounts and binCenters have at most a few hundred values, so copying
  // them into double arrays makes subsequent code less dispatch-y.
  vtkNew<vtkDoubleArray> counts;
  counts->DeepCopy(binCounts);
  vtkNew<vtkDoubleArray> centers;
  centers->DeepCopy(binCenters);

  auto centersRange = vtk::DataArrayValueRange(centers.Get());

  vtkSmartPointer<vtkDoubleArray> histogram = counts;
  if (this->LogScaleHistogram)
  {
    auto logH = vtk::TakeSmartPointer(vtkDoubleArray::New());
    logH->SetNumberOfComponents(1);
    logH->SetNumberOfTuples(counts->GetNumberOfTuples());
    ::Log1P(counts.Get(), logH.Get());
    histogram = logH;
  }

  vtkNew<vtkDoubleArray> smoothedArray;
  smoothedArray->SetNumberOfComponents(1);
  smoothedArray->SetNumberOfTuples(histogram->GetNumberOfTuples());
  ::SmoothBinCounts(histogram.Get(), smoothedArray.Get(), this->SmoothingWidth);
  auto smoothedRange = vtk::DataArrayValueRange(smoothedArray.Get());

  auto derivative = ::Differentiate(smoothedArray.Get());
  if (this->UseSecondDerivative)
  {
    derivative = ::Differentiate(derivative.Get());
  }
  auto curve = vtk::DataArrayValueRange(derivative.Get());
  double maxSlopeMagnitudeInTent = 0;
  vtkIdType steepestBin = -1;
  const double maxSmoothed = *std::max_element(smoothedRange.begin(), smoothedRange.end());
  auto result = vtkSmartPointer<vtkPiecewiseFunction>::New();
  for (vtkIdType i = 0; i < curve.size(); ++i)
  {
    if (i == 0)
    {
      result->AddPoint(centersRange[i], 0.0);
    }
    else if (i < curve.size() - 1)
    {
      // zero crossings
      if ((curve[i - 1] < 0 && curve[i] >= 0) || (curve[i - 1] >= 0 && curve[i] < 0))
      {
        if (steepestBin >= 0)
        {
          const double apexHeight = 1.0 - smoothedRange[steepestBin] / maxSmoothed;
          result->AddPoint(centersRange[steepestBin], apexHeight);
        }
        result->AddPoint(centersRange[i], 0.0);
        maxSlopeMagnitudeInTent = 0.0;
        steepestBin = -1;
      }
      else if (std::abs(curve[i]) > maxSlopeMagnitudeInTent)
      {
        maxSlopeMagnitudeInTent = std::abs(curve[i]);
        steepestBin = i;
      }
    }
    else
    {
      if (steepestBin >= 0)
      {
        const double apexHeight = 1.0 - smoothedRange[steepestBin] / maxSmoothed;
        result->AddPoint(centersRange[steepestBin], apexHeight);
      }
      result->AddPoint(centersRange[i], 0.0);
    }
  }

  if (h)
  {
    h->DeepCopy(histogram);
  }
  if (smoothed)
  {
    smoothed->DeepCopy(smoothedArray);
  }
  if (slope)
  {
    slope->DeepCopy(derivative);
  }
  return result;
}

VTK_ABI_NAMESPACE_END
