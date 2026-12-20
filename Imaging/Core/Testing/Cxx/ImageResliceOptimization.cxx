// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

// Numerically compare vtkImageReslice with Optimization On vs Off.
// When Optimization is On (the default), vtkImageReslice will use a more
// efficient code path if the transformation aligns the input axes with any
// permutation of the output axes. The results of the optimized code path
// should be within a tight numerical tolerance of the unoptimized code path.

#include "vtkImageBSplineInterpolator.h"
#include "vtkImageData.h"
#include "vtkImageReslice.h"
#include "vtkImageSincInterpolator.h"
#include "vtkMatrix4x4.h"
#include "vtkNew.h"
#include "vtkPointData.h"
#include "vtkRTAnalyticSource.h"

#include <iostream>

int ImageResliceOptimization(int, char*[])
{
  bool success = true;

  // one dimension of the input is intentionally odd,
  // and one dimension is intentionally very small
  vtkNew<vtkRTAnalyticSource> source;
  source->SetWholeExtent(0, 99, 0, 24, 0, 1);
  source->Update();

  // make a copy so that we can modify the data for testing
  vtkNew<vtkImageData> input;
  input->DeepCopy(source->GetOutput());

  vtkNew<vtkImageReslice> reslice1;
  reslice1->SetInputData(input);
  reslice1->SetOutputSpacing(1.0, 1.0, 1.0);

  vtkNew<vtkImageReslice> reslice2;
  reslice2->SetInputData(input);
  reslice2->SetOutputSpacing(1.0, 1.0, 1.0);
  reslice2->OptimizationOff();

  // different interpolator methods are used when when optimization is on
  vtkNew<vtkImageBSplineInterpolator> bsplineInterpolator1;
  vtkNew<vtkImageBSplineInterpolator> bsplineInterpolator2;

  // use of Antialiasing covers more code in the sinc interpolator
  vtkNew<vtkImageSincInterpolator> sincInterpolator1;
  vtkNew<vtkImageSincInterpolator> sincInterpolator2;
  sincInterpolator1->AntialiasingOn();
  sincInterpolator2->AntialiasingOn();

  // use a permutation method to trigger the path we want to test
  vtkNew<vtkMatrix4x4> permutationMatrix;

  double permutations[6][16] = { // test various orientations
    { 1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 1.0 },
    { 1.0, 0.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, -1.0, 0.0, 0.0, 0.0, 0.0, 0.0, 1.0 },
    { 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 1.0 },
    { 0.0, 1.0, 0.0, 0.0, -1.0, 0.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 1.0 },
    { 0.0, 0.0, 1.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 0.0, 1.0 },
    { 0.0, 0.0, -1.0, 0.0, 0.0, 1.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 1.0 }
  };

  double spacings[3][3] = {
    // test various input spacings
    { 1.0, 1.0, 1.0 }, // baseline
    { 0.5, 1.0, 3.0 }, // simple fractions with exact binary representations
    { 0.3, 0.7071067811865476, 3.141592653589793 } // repeating fractions and irrationals
  };

  int interpolationMode[5] = { // test the interplation modes
    VTK_NEAREST_INTERPOLATION, VTK_LINEAR_INTERPOLATION, VTK_CUBIC_INTERPOLATION, -1, -2
  };
  double borderThickness[3] = { 0.0, 0.5, 1.0 }; // test border
  int slabSlices[3] = { 1, 2, 5 };               // test odd and even slab thickness
  int slabMode[4] = {                            // test slab composition modes
    VTK_IMAGE_SLAB_MIN, VTK_IMAGE_SLAB_MAX, VTK_IMAGE_SLAB_MEAN, VTK_IMAGE_SLAB_SUM
  };

  int numSpacings = 3;
  int numPermutations = 6;
  int numInterpolationModes = 5;
  int numBorderThicknesses = 3;
  int numSlabSlices = 3;
  int numSlabModes = 4;

  int testCounter = 0; // to count total tests performed
  int failCounter = 0; // to count failures
  int count1 =
    numSpacings * numPermutations * numInterpolationModes * numBorderThicknesses * numSlabSlices;
  for (int i = 0; i < count1; ++i)
  {
    int permutationIndex =
      i / (numSpacings * numInterpolationModes * numBorderThicknesses * numSlabSlices);
    int remainder =
      i % (numSpacings * numInterpolationModes * numBorderThicknesses * numSlabSlices);
    int spacingIndex = remainder / (numInterpolationModes * numBorderThicknesses * numSlabSlices);
    remainder %= (numInterpolationModes * numBorderThicknesses * numSlabSlices);
    int interpolationModeIndex = remainder / (numBorderThicknesses * numSlabSlices);
    remainder %= (numBorderThicknesses * numSlabSlices);
    int borderThicknessIndex = remainder / numSlabSlices;
    int slabSlicesIndex = remainder % numSlabSlices;

    permutationMatrix->DeepCopy(permutations[permutationIndex]);
    reslice1->SetResliceAxes(permutationMatrix);
    reslice2->SetResliceAxes(permutationMatrix);

    input->SetSpacing(spacings[spacingIndex]);
    input->GetPointData()->GetScalars()->Modified(); // to force re-execution

    if (interpolationMode[interpolationModeIndex] == -1)
    {
      // the "-1" is a hint to use a windowed sinc interpolator
      reslice1->SetInterpolator(sincInterpolator1);
      reslice2->SetInterpolator(sincInterpolator2);
    }
    else if (interpolationMode[interpolationModeIndex] == -2)
    {
      // the "-2" is a hint to use a bspline interpolator
      reslice1->SetInterpolator(bsplineInterpolator1);
      reslice2->SetInterpolator(bsplineInterpolator2);
    }
    else
    {
      // remove interpolator if it was previously enabled
      reslice1->SetInterpolator(nullptr);
      reslice1->SetInterpolationMode(interpolationMode[interpolationModeIndex]);
      reslice2->SetInterpolator(nullptr);
      reslice2->SetInterpolationMode(interpolationMode[interpolationModeIndex]);
    }

    if (borderThicknessIndex == 0)
    {
      reslice1->BorderOff();
      reslice2->BorderOff();
    }
    else
    {
      reslice1->BorderOn();
      reslice1->SetBorderThickness(borderThickness[borderThicknessIndex]);
      reslice2->BorderOn();
      reslice2->SetBorderThickness(borderThickness[borderThicknessIndex]);
    }

    // note: if number of slices is one, then no slab composition is done
    reslice1->SetSlabNumberOfSlices(slabSlices[slabSlicesIndex]);
    reslice2->SetSlabNumberOfSlices(slabSlices[slabSlicesIndex]);

    // only set slab mode if multiple slab slices are used
    int count2 = (slabSlicesIndex == 0 ? 1 : numSlabModes + 2);
    for (int j = 0; j < count2; ++j)
    {
      bool partSuccess = true;

      // the final two slab modes (mean and sum) can use trapezoid integration,
      // which is why we loop over "numSlabModes + 2" instead of "numSlabModes"
      bool useTrapezoidIntegration = (j >= numSlabModes);
      int slabModeIndex = (useTrapezoidIntegration ? j - 2 : j);

      reslice1->SetSlabMode(slabMode[slabModeIndex]);
      reslice2->SetSlabMode(slabMode[slabModeIndex]);

      if (slabSlicesIndex > 0 && useTrapezoidIntegration)
      {
        reslice1->SlabTrapezoidIntegrationOn();
        reslice2->SlabTrapezoidIntegrationOn();
      }
      else
      {
        reslice1->SlabTrapezoidIntegrationOff();
        reslice2->SlabTrapezoidIntegrationOff();
      }

      // update optimized and unoptimized reslicers
      reslice1->Update();
      reslice2->Update();

      // numerically compare their outputs
      vtkDataArray* array1 = reslice1->GetOutput()->GetPointData()->GetScalars();
      vtkDataArray* array2 = reslice2->GetOutput()->GetPointData()->GetScalars();

      // first, ensure that the voxel count is the same
      if (array1->GetNumberOfTuples() != array2->GetNumberOfTuples())
      {
        std::cerr << "Array size vs. no optimization: " << array1->GetNumberOfTuples()
                  << " != " << array2->GetNumberOfTuples() << std::endl;
        partSuccess = false;
      }
      else
      {
        for (vtkIdType k = 0; k < array1->GetNumberOfTuples(); ++k)
        {
          double v1 = array1->GetTuple1(k);
          double v2 = array2->GetTuple1(k);

          constexpr double tolerance = 1e-4;
          if ((v1 - v2) * (v1 - v2) > tolerance * tolerance)
          {
            int dims[3];
            reslice1->GetOutput()->GetDimensions(dims);
            int xIdx = static_cast<int>(k % dims[0]);
            int yIdx = static_cast<int>((k / dims[0]) % dims[1]);
            int zIdx = static_cast<int>(k / (dims[0] * dims[1]));
            std::cout << std::endl;
            std::cout << "At index " << k << ": (" << xIdx << "," << yIdx << "," << zIdx << ") in ["
                      << dims[0] << "," << dims[1] << "," << dims[2] << "]:" << std::endl;
            std::cerr << "Difference vs. no optimization: " << v1 << " - " << v2
                      << " == " << (v1 - v2) << std::endl;
            partSuccess = false;
          }
        }
      }

      ++testCounter;
      if (!partSuccess)
      {
        ++failCounter;
        success = false;

        std::cerr << std::endl;
        std::cerr << "State for the failures listed above:" << std::endl;

        double spacing[3];
        input->GetSpacing(spacing);
        std::cerr << "InputSpacing: " << spacing[0] << " " << spacing[1] << " " << spacing[2]
                  << std::endl;

        reslice1->GetOutputSpacing(spacing);
        std::cerr << "OutputSpacing: " << spacing[0] << " " << spacing[1] << " " << spacing[2]
                  << std::endl;

        if (interpolationMode[interpolationModeIndex] == -1)
        {
          std::cerr << "InterpolationMode: Sinc" << std::endl;
        }
        else if (interpolationMode[interpolationModeIndex] == -2)
        {
          std::cerr << "InterpolationMode: BSpline" << std::endl;
        }
        else
        {
          std::cerr << "InterpolationMode: " << reslice1->GetInterpolationModeAsString()
                    << std::endl;
        }

        std::cerr << "Border: " << (reslice1->GetBorder() ? "On" : "Off") << std::endl;
        if (reslice1->GetBorder())
        {
          std::cerr << "BorderThickness: " << reslice1->GetBorderThickness() << std::endl;
        }

        if (slabSlicesIndex > 0)
        {
          std::cerr << "SlabNumberOfSlices: " << reslice1->GetSlabNumberOfSlices() << std::endl;
          std::cerr << "SlabMode: " << reslice1->GetSlabModeAsString() << std::endl;
          std::cerr << "SlabTrapezoidIntegration: "
                    << (reslice1->GetSlabTrapezoidIntegration() ? "On" : "Off") << std::endl;
        }

        const double* element = permutations[permutationIndex];
        std::cerr << "ResliceAxes:" << std::endl;
        for (int row = 0; row < 4; ++row)
        {
          std::cerr << "   ";
          for (int col = 0; col < 4; ++col)
          {
            std::cerr << " " << element[row * 4 + col];
          }
          std::cerr << std::endl;
        }
        std::cerr << std::endl;
      }
    }
  }

  std::cerr << "Passed " << (testCounter - failCounter) << " of " << testCounter
            << " parameter combinations." << std::endl;

  return (success ? EXIT_SUCCESS : EXIT_FAILURE);
}
