// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * Shared scaffolding for the tests of vtkWebGPUImageResliceMapper: a synthetic image, and a
 * comparison of the frame the mapper drew with what vtkImageResliceToColors computes on the CPU
 * for the same slice.
 *
 * The superclass keeps its reslice filter configured for the slice on the screen even when the
 * image is sliced on the GPU. With ResampleToScreenPixels on, SeparateWindowLevelOperation off
 * and a slice that faces a camera in parallel projection, the output of that filter has one
 * pixel per pixel of the renderer, already colored. The comparison executes the filter and
 * checks the frame against it pixel by pixel.
 *
 * An image baseline would not do for this: a slice that is off by a fraction of a voxel, or a
 * 16 bit value that lost its low bits, still looks right.
 */

#ifndef vtkWebGPUImageResliceTestHelpers_h
#define vtkWebGPUImageResliceTestHelpers_h

#include "vtkDataArray.h"
#include "vtkImageData.h"
#include "vtkImageProperty.h"
#include "vtkImageResliceMapper.h"
#include "vtkImageResliceToColors.h"
#include "vtkImageSlice.h"
#include "vtkMath.h"
#include "vtkNew.h"
#include "vtkPointData.h"
#include "vtkRenderWindow.h"
#include "vtkSmartPointer.h"
#include "vtkUnsignedCharArray.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

namespace vtkWebGPUImageResliceTest
{

// A renderer background that eight bits hold exactly.
const double Background[3] = { 51.0 / 255.0, 102.0 / 255.0, 153.0 / 255.0 };

/**
 * Half the range of the values MakeImage() writes. An unsigned char only has room for a small
 * one.
 */
inline double Amplitude(int scalarType)
{
  return scalarType == VTK_UNSIGNED_CHAR ? 100.0 : 400.0;
}

/**
 * The middle of the range of the values MakeImage() writes.
 */
inline double Middle(int scalarType, double offset)
{
  return scalarType == VTK_UNSIGNED_CHAR ? 120.0 : offset;
}

/**
 * Configure \a mapper so that the reslice filter of its superclass produces the colors of the
 * screen pixels, which is what CompareWithCPU() needs.
 */
inline void ConfigureForComparison(vtkImageResliceMapper* mapper)
{
  mapper->SliceFacesCameraOn();
  mapper->SliceAtFocalPointOn();
  mapper->ResampleToScreenPixelsOn();
  mapper->AutoAdjustImageQualityOff();
  mapper->SeparateWindowLevelOperationOff();
}

// A smooth field with a large origin, anisotropic spacing and a rotated direction matrix, so
// that every term of the slice to voxel transform matters.
inline vtkSmartPointer<vtkImageData> MakeImage(
  int scalarType, int components, double offset, const int dimensions[3] = nullptr)
{
  const int defaultDimensions[3] = { 40, 36, 28 };
  if (dimensions == nullptr)
  {
    dimensions = defaultDimensions;
  }
  vtkNew<vtkImageData> image;
  image->SetDimensions(dimensions);
  image->SetSpacing(0.9, 1.2, 1.7);
  image->SetOrigin(1200.0, -830.0, 415.0);
  const double angle = vtkMath::RadiansFromDegrees(20.0);
  const double direction[9] = { std::cos(angle), -std::sin(angle), 0.0, std::sin(angle),
    std::cos(angle), 0.0, 0.0, 0.0, 1.0 };
  image->SetDirectionMatrix(direction);
  image->AllocateScalars(scalarType, components);

  vtkDataArray* scalars = image->GetPointData()->GetScalars();
  const double amplitude = Amplitude(scalarType);
  const double middle = Middle(scalarType, offset);
  vtkIdType id = 0;
  for (int k = 0; k < dimensions[2]; ++k)
  {
    for (int j = 0; j < dimensions[1]; ++j)
    {
      for (int i = 0; i < dimensions[0]; ++i, ++id)
      {
        for (int c = 0; c < components; ++c)
        {
          double wave = std::sin(0.31 * i + 0.4 * c) * std::cos(0.23 * j) * std::cos(0.37 * k + c);
          if ((components == 2 || components == 4) && c == components - 1)
          {
            // The last component is the opacity. Keep it above zero, so that a transparent
            // pixel can only be one that lies outside the image.
            wave = 0.2 + 0.35 * (wave + 1.0);
          }
          const double value = middle + amplitude * wave;
          scalars->SetComponent(id, c, scalarType == VTK_FLOAT ? value : std::floor(value));
        }
      }
    }
  }
  return image;
}

/**
 * How a frame is judged.
 */
struct Comparison
{
  // The share of the compared pixels that may differ by more than two levels of the eight bit
  // colors. Zero where the result is smooth. Nearest neighbor interpolation jumps from one voxel
  // to the next, a lookup table from one color to the next and a slab from one number of
  // samples to the next, and a position that differs in its last bits, as 32 bit and 64 bit
  // arithmetic do, then lands on the other side now and then.
  double AllowedOutliers = 0.0;
  // A frame with fewer pixels than this inside the image, or outside of it, checks too little.
  std::size_t MinimumInside = 4000;
  std::size_t MinimumOutside = 1000;
};

/**
 * One image of the frame, as vtkImageResliceToColors computed it for the pixels of the window.
 */
struct Layer
{
  // RGBA, one tuple per pixel. A pixel outside the image has an alpha of zero.
  vtkSmartPointer<vtkUnsignedCharArray> Colors;
  // The colors before parts of the image were cut out of them, as the squares of a
  // checkerboard are, for a comparison that has to know where the outline of the image is.
  vtkSmartPointer<vtkUnsignedCharArray> Whole;
  // The opacity of the vtkImageProperty.
  double Opacity = 1.0;
  // An opaque color drawn under the image, where the image is.
  bool Backing = false;
  double BackingColor[3] = { 0.0, 0.0, 0.0 };
};

/**
 * Execute the reslice filter of \a mapper the way the superclass does when it slices on the CPU,
 * and return a copy of the colors it computes for the pixels of \a window, or nullptr when
 * the filter did not produce one RGBA tuple per pixel. \a mapper must have been set up with
 * ConfigureForComparison() and rendered.
 */
inline vtkSmartPointer<vtkUnsignedCharArray> ComputeOnCPU(
  vtkRenderWindow* window, vtkImageResliceMapper* mapper)
{
  // The mapper leaves its filter connected and configured for the slice it drew, so updating
  // the filter is all it takes.
  vtkImageResliceToColors* reslice = mapper->GetImageReslice();
  const double borderThickness = reslice->GetBorderThickness();
  if (mapper->GetSlabThickness() == 0.0)
  {
    // The superclass asks the filter for a border of a whole voxel and lets the polygon it
    // draws trim that to the half voxel the image has. Nothing trims the output here.
    reslice->SetBorderThickness(0.5);
  }
  reslice->UpdateWholeExtent();
  reslice->SetBorderThickness(borderThickness);

  const int* size = window->GetSize();
  vtkImageData* output = reslice->GetOutput();
  int dimensions[3];
  output->GetDimensions(dimensions);
  auto* colors = vtkUnsignedCharArray::SafeDownCast(output->GetPointData()->GetScalars());
  if (dimensions[0] != size[0] || dimensions[1] != size[1] || colors == nullptr ||
    colors->GetNumberOfComponents() != 4)
  {
    std::cout << "The reslice output is " << dimensions[0] << "x" << dimensions[1] << " for a "
              << size[0] << "x" << size[1] << " window\n";
    return nullptr;
  }
  auto copy = vtkSmartPointer<vtkUnsignedCharArray>::New();
  copy->DeepCopy(colors);
  return copy;
}

/**
 * Compare the frame \a window holds with \a layers blended in order over Background. Returns
 * whether they agree, and prints a line that starts with \a name.
 */
inline bool CompareLayers(const std::string& name, vtkRenderWindow* window,
  const std::vector<Layer>& layers, const Comparison& comparison = Comparison())
{
  const int* size = window->GetSize();
  const vtkIdType pixelCount = static_cast<vtkIdType>(size[0]) * size[1];
  vtkNew<vtkUnsignedCharArray> drawn;
  window->GetPixelData(0, 0, size[0] - 1, size[1] - 1, /*front=*/1, drawn);
  bool valid = drawn->GetNumberOfTuples() == pixelCount;
  for (const Layer& layer : layers)
  {
    valid = valid && layer.Colors != nullptr && layer.Colors->GetNumberOfTuples() == pixelCount;
    valid = valid && (layer.Whole == nullptr || layer.Whole->GetNumberOfTuples() == pixelCount);
  }
  if (!valid)
  {
    std::cout << "FAILED " << name << ": there is no reference for every pixel of the frame\n";
    return false;
  }

  // A pixel is compared when it and its eight neighbors are all inside an image, or all
  // outside of it, for every image. The outline of an image is a pixel wide question of
  // rounding, and so is the outline of what was cut out of it.
  const auto covers = [&](vtkUnsignedCharArray* colors, int x, int y)
  { return colors->GetTypedComponent(static_cast<vtkIdType>(y) * size[0] + x, 3) != 0; };
  const auto covered = [&](const Layer& layer, int x, int y) { return covers(layer.Colors, x, y); };
  std::size_t inside = 0;
  std::size_t outside = 0;
  std::size_t wrong = 0;
  int largest = 0;
  double total = 0.0;
  for (int y = 1; y + 1 < size[1]; ++y)
  {
    for (int x = 1; x + 1 < size[0]; ++x)
    {
      bool uniform = true;
      bool anyCovered = false;
      for (const Layer& layer : layers)
      {
        const bool here = covered(layer, x, y);
        anyCovered = anyCovered || here;
        const bool whole = layer.Whole != nullptr && covers(layer.Whole, x, y);
        for (int dy = -1; dy <= 1 && uniform; ++dy)
        {
          for (int dx = -1; dx <= 1 && uniform; ++dx)
          {
            uniform = covered(layer, x + dx, y + dy) == here &&
              (layer.Whole == nullptr || covers(layer.Whole, x + dx, y + dy) == whole);
          }
        }
      }
      if (!uniform)
      {
        continue;
      }

      const vtkIdType pixel = static_cast<vtkIdType>(y) * size[0] + x;
      double reference[3] = { 255.0 * Background[0], 255.0 * Background[1], 255.0 * Background[2] };
      for (const Layer& layer : layers)
      {
        const double alpha = layer.Opacity * layer.Colors->GetTypedComponent(pixel, 3) / 255.0;
        if (alpha == 0.0)
        {
          continue;
        }
        for (int c = 0; c < 3; ++c)
        {
          const double under = layer.Backing ? 255.0 * layer.BackingColor[c] : reference[c];
          reference[c] = layer.Colors->GetTypedComponent(pixel, c) * alpha + under * (1.0 - alpha);
        }
      }
      int difference = 0;
      for (int c = 0; c < 3; ++c)
      {
        difference = std::max(difference,
          static_cast<int>(std::abs(drawn->GetTypedComponent(pixel, c) - reference[c]) + 0.5));
      }
      (anyCovered ? inside : outside) += 1;
      largest = std::max(largest, difference);
      total += difference;
      wrong += difference > 2 ? 1 : 0;
    }
  }

  const std::size_t compared = inside + outside;
  const std::size_t allowed = static_cast<std::size_t>(comparison.AllowedOutliers * compared);
  const bool enough = inside >= comparison.MinimumInside && outside >= comparison.MinimumOutside;
  const bool passed = enough && wrong <= allowed;
  std::cout << (passed ? "passed " : "FAILED ") << name << ": " << inside << " pixels inside, "
            << outside << " outside, largest difference " << largest << ", mean "
            << (compared > 0 ? total / compared : 0.0) << ", " << wrong << " above 2 (" << allowed
            << " allowed)\n";
  return passed;
}

/**
 * The layer \a slice contributes to a frame: the colors its mapper computes on the CPU, with the
 * opacity and the backing of its property.
 */
inline Layer MakeLayer(vtkRenderWindow* window, vtkImageSlice* slice)
{
  Layer layer;
  layer.Colors = ComputeOnCPU(window, vtkImageResliceMapper::SafeDownCast(slice->GetMapper()));
  vtkImageProperty* property = slice->GetProperty();
  layer.Opacity = property->GetOpacity();
  layer.Backing = property->GetBacking() != 0;
  property->GetBackingColor(layer.BackingColor);
  return layer;
}

/**
 * Compare the frame \a window holds with the slice vtkImageResliceToColors computes for the
 * mapper of \a slice, which must have been set up with ConfigureForComparison() and drawn over
 * Background.
 */
inline bool CompareWithCPU(const std::string& name, vtkRenderWindow* window, vtkImageSlice* slice,
  const Comparison& comparison = Comparison())
{
  return CompareLayers(name, window, { MakeLayer(window, slice) }, comparison);
}

} // namespace vtkWebGPUImageResliceTest

#endif
