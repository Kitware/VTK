// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

/**
 * @class vtkOpacityTransferFunctionInitializer
 * @brief Automatically initialize a 1-dimensional opacity function using the
 * 1-D histogram of the scalar values.
 */

#ifndef vtkOpacityTransferFunctionInitializer_h
#define vtkOpacityTransferFunctionInitializer_h

#include "vtkObject.h"

#include "vtkPiecewiseFunction.h"     // for return
#include "vtkRenderingVolumeModule.h" // for export macro
#include "vtkWrappingHints.h"         // For VTK_MARSHALAUTO

VTK_ABI_NAMESPACE_BEGIN
class vtkDataArray;

class VTKRENDERINGVOLUME_EXPORT VTK_MARSHALAUTO vtkOpacityTransferFunctionInitializer
  : public vtkObject
{
public:
  static vtkOpacityTransferFunctionInitializer* New();
  vtkTypeMacro(vtkOpacityTransferFunctionInitializer, vtkObject);
  void PrintSelf(ostream& os, vtkIndent indent) override;

  ///@{
  /**
   * Selects whether Create1D() looks for tents in the logarithm of the histogram.
   *
   * A few bins often hold far more voxels than the rest, such as those of the background scalar
   * value. When turned on, Create1D() replaces each bin count with log(1 + count), so that the
   * shape of the small bins matters too. When turned off, it uses the counts as they are, and the
   * largest bins dominate.
   *
   * This affects both the positions of the tents and their opacities. When turned off, most tents
   * are nearly opaque if a few bins hold most of the voxels. The default is on.
   */
  vtkSetMacro(LogScaleHistogram, bool);
  vtkBooleanMacro(LogScaleHistogram, bool);
  vtkGetMacro(LogScaleHistogram, bool);
  ///@}

  ///@{
  /**
   * Sets how strongly Create1D() smooths the histogram before it looks for tents, in bins.
   *
   * The width is the standard deviation of a Gaussian distribution. A larger width removes more of
   * the small bumps in the histogram, which usually gives fewer and wider tents. A smaller width
   * keeps more detail, but noise can then create tents of its own.
   *
   * Because the width counts bins, the same width covers a larger range of scalar values when the
   * histogram has fewer bins. The smallest width is 1. The default is 6.
   *
   * @note The smoothing algorithm is similar to that of
   * https://people.csail.mit.edu/jsolomon/assets/smooth_local_histograms.pdf (section 3 Histogram
   * properties)
   */
  vtkSetClampMacro(SmoothingWidth, double, 1, 50);
  vtkGetMacro(SmoothingWidth, double);
  ///@}

  ///@{
  /**
   * Selects the curve whose zero crossings separate the tents in Create1D().
   *
   * When on, Create1D() uses the second derivative of the smoothed histogram, so tents meet at its
   * inflection points. When off, it uses the first derivative, so tents meet at its peaks and
   * valleys, which usually gives fewer tents. The default is on.
   */
  vtkSetMacro(UseSecondDerivative, bool);
  vtkBooleanMacro(UseSecondDerivative, bool);
  vtkGetMacro(UseSecondDerivative, bool);
  ///@}

  /**
   * Creates a 1D piecewise function from the histogram of a volume's scalar values that maps the
   * scalar values to opacities.
   *
   * This function is a sequence of tent functions. Opacity is 0 when two tents meet and peaks in
   * between. Create1D() builds the piecewise function in four steps:
   *
   * 1. It takes log(1 + count) of every bin if LogScaleHistogram is on, then smooths the result
   *    with a Gaussian whose standard deviation is SmoothingWidth bins.
   * 2. It computes the derivative that UseSecondDerivative determines. Tents meet where this curve
   *    crosses zero. The first tent starts at the first bin and the last one ends at the last bin.
   * 3. It puts each apex at the bin where the curve is farthest from zero.
   * 4. It sets the opacity of each apex to 1 - s / max(s), where s is the smoothed histogram at
   *    that bin and max(s) is its largest value. Common scalar values are therefore almost
   *    transparent and rare ones are almost opaque.
   *
   * The optional output arrays receive one value per bin and should be floating point arrays.
   *
   * @param binCounts Number of voxels in each bin, one component.
   * @param binCenters Scalar value at the center of each bin, in increasing order, with as many
   * values as @a binCounts.
   * @param histogram Optional output array. Receives the histogram before smoothing, log scaled if
   * LogScaleHistogram is on.
   * @param smoothed Optional output array. Receives the smoothed histogram.
   * @param slope Optional output array. Receives the derivative that UseSecondDerivative selects.
   * @return A new vtkPiecewiseFunction that maps scalar values to opacities from 0 to 1.
   */
  vtkSmartPointer<vtkPiecewiseFunction> Create1D(vtkDataArray* binCounts, vtkDataArray* binCenters,
    vtkDataArray* histogram = nullptr, vtkDataArray* smoothed = nullptr,
    vtkDataArray* slope = nullptr);

protected:
  vtkOpacityTransferFunctionInitializer();
  ~vtkOpacityTransferFunctionInitializer() override;

  bool LogScaleHistogram = true;
  double SmoothingWidth = 6.0;
  bool UseSecondDerivative = true;

private:
  vtkOpacityTransferFunctionInitializer(const vtkOpacityTransferFunctionInitializer&) = delete;
  void operator=(const vtkOpacityTransferFunctionInitializer&) = delete;
};

VTK_ABI_NAMESPACE_END

#endif
