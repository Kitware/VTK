// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

// Compares what vtkWebGPUImageResliceMapper draws with what vtkImageResliceToColors computes on
// the CPU for the same slice, for every interpolation and slab mode, for several scalar types
// and for several orientations of the camera. See vtkWebGPUImageResliceTestHelpers.h.

#include "vtkWebGPUImageResliceTestHelpers.h"

#include "vtkCamera.h"
#include "vtkColorTransferFunction.h"
#include "vtkImageData.h"
#include "vtkImageResliceToColors.h"
#include "vtkLookupTable.h"
#include "vtkRenderer.h"
#include "vtkWebGPUImageResliceMapper.h"

#include <cmath>
#include <string>
#include <utility>
#include <vector>

namespace
{
using namespace vtkWebGPUImageResliceTest;

struct Case
{
  std::string Name;
  int ScalarType = VTK_SHORT;
  int Components = 1;
  int Interpolation = VTK_LINEAR_INTERPOLATION;
  double SlabThickness = 0.0;
  int SlabType = VTK_IMAGE_SLAB_MEAN;
  bool Border = false;
  bool UseTable = false;
  // Camera rotations, in degrees.
  double Azimuth = 0.0;
  double Elevation = 0.0;
  double Roll = 0.0;
  // Where the middle of the scalar range lies. Large values check that nothing is stored in a
  // format that drops low bits.
  double Offset = 1000.0;
  // A negative window draws the image inverted.
  bool NegativeWindow = false;
  // Some voxels are NaN, which a lookup table has a color of its own for.
  bool NanVoxels = false;
  // Planes of 0 and 65535 alternate along z, the slice lies exactly on a plane of zeros, and
  // the window is one unit wide: the smallest part of a neighboring plane shows.
  bool OnVoxelPlane = false;
  // For OnVoxelPlane: the number of planes, the plane, and how far below it the slice lies.
  int Planes = 0;
  int Plane = -1;
  double BelowPlane = 0.0;
  // A color transfer function instead of a lookup table.
  bool UseTransferFunction = false;
  // For OnVoxelPlane: every other plane is NaN and the rest holds one value, so the slice
  // lies on finite voxels next to planes of NaN.
  bool NanNeighbors = false;
  // For OnVoxelPlane: all voxels are 65535, under a window one unit wide.
  bool Constant = false;
  // The voxels hold 0 to 13, and a table of seven colors covers exactly that range, with a
  // color of its own for values above it.
  bool EndpointTable = false;
  // For OnVoxelPlane: the planes at both ends are 65535 and the rest is zero, and a slab sums
  // the whole image under a window narrow enough to show a sum that is off by a few units.
  bool HighContrastSlab = false;
  // For OnVoxelPlane: planes of NaN in a slab that takes the smallest or the largest sample.
  // 1: the planes at both ends are NaN, so the last sample is. 2: the plane in the middle is
  // NaN and the planes on either side of it differ, so a sample follows the NaN.
  int NanSlab = 0;
  // The image has no direction matrix, so that a slice facing the camera is aligned with its
  // axes, and vtkImageReslice takes the path it has for permutations of the axes.
  bool AxisAligned = false;
  // When above zero, the number of planes of the image along z.
  int Depth = 0;
  // A window and a level of their own, the level as an offset from the middle of the values.
  bool SetWindow = false;
  double Window = 0.0;
  double LevelOffset = 0.0;
  // For UseTable: the alpha of the table, and how it maps several components, or -1 for the
  // default.
  double TableAlpha = 1.0;
  int TableVectorMode = -1;
  // Which of the tests runs the case. See the end of the file.
  std::string Group;
};

bool RunCase(const Case& test)
{
  const int planes[3] = { 12, 10, test.Planes };
  const int deep[3] = { 40, 36, test.Depth };
  auto image = MakeImage(test.ScalarType, test.Components, test.Offset,
    test.Planes > 0 ? planes : (test.Depth > 0 ? deep : nullptr));
  if (test.AxisAligned)
  {
    const double identity[9] = { 1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0 };
    image->SetDirectionMatrix(identity);
  }
  const double amplitude = Amplitude(test.ScalarType);
  const double middle = Middle(test.ScalarType, test.Offset);
  int dimensions[3];
  image->GetDimensions(dimensions);
  vtkDataArray* scalars = image->GetPointData()->GetScalars();
  if (test.NanVoxels)
  {
    for (vtkIdType i = 0; i < scalars->GetNumberOfTuples(); i += 7)
    {
      scalars->SetComponent(i, 0, vtkMath::Nan());
    }
  }
  if (test.OnVoxelPlane)
  {
    const vtkIdType planeSize = static_cast<vtkIdType>(dimensions[0]) * dimensions[1];
    for (vtkIdType i = 0; i < scalars->GetNumberOfTuples(); ++i)
    {
      const double even = test.NanNeighbors ? middle : (test.Constant ? 65535.0 : 0.0);
      const double odd = test.NanNeighbors ? vtkMath::Nan() : 65535.0;
      scalars->SetComponent(i, 0, ((i / planeSize) % 2 == 0) ? even : odd);
    }
  }
  if (test.EndpointTable)
  {
    for (vtkIdType i = 0; i < scalars->GetNumberOfTuples(); ++i)
    {
      scalars->SetComponent(i, 0, static_cast<double>(i % 14));
    }
  }
  if (test.NanSlab != 0)
  {
    const vtkIdType planeSize = static_cast<vtkIdType>(dimensions[0]) * dimensions[1];
    const vtkIdType last = dimensions[2] - 1;
    const vtkIdType center = dimensions[2] / 2;
    for (vtkIdType i = 0; i < scalars->GetNumberOfTuples(); ++i)
    {
      const vtkIdType plane = i / planeSize;
      double value = middle;
      if (test.NanSlab == 1)
      {
        value = (plane == 0 || plane == last) ? vtkMath::Nan() : middle;
      }
      else if (plane == center)
      {
        value = vtkMath::Nan();
      }
      else
      {
        value = middle + (plane < center ? -0.5 : 0.5) * amplitude;
      }
      scalars->SetComponent(i, 0, value);
    }
  }
  if (test.HighContrastSlab)
  {
    const vtkIdType planeSize = static_cast<vtkIdType>(dimensions[0]) * dimensions[1];
    for (vtkIdType i = 0; i < scalars->GetNumberOfTuples(); ++i)
    {
      const vtkIdType plane = i / planeSize;
      scalars->SetComponent(i, 0, (plane == 0 || plane == dimensions[2] - 1) ? 65535.0 : 0.0);
    }
  }

  vtkNew<vtkImageResliceMapper> created;
  auto* mapper = vtkWebGPUImageResliceMapper::SafeDownCast(created);
  if (mapper == nullptr)
  {
    std::cout << "FAILED " << test.Name << ": the factory did not return the WebGPU mapper\n";
    return false;
  }
  mapper->SetInputData(image);
  ConfigureForComparison(mapper);
  mapper->SetBorder(test.Border);
  mapper->SetSlabThickness(test.SlabThickness);
  mapper->SetSlabType(test.SlabType);
  if (test.Constant)
  {
    // Close to 900 samples: past 512 of them a 32 bit float holds their sum in steps of four.
    mapper->SetSlabSampleFactor(4);
  }

  vtkNew<vtkImageSlice> slice;
  slice->SetMapper(mapper);
  vtkImageProperty* property = slice->GetProperty();
  property->SetInterpolationType(test.Interpolation);
  // A sum over a slab is a much larger number than a voxel.
  const double scale =
    (test.SlabThickness > 0.0 && test.SlabType == VTK_IMAGE_SLAB_SUM) ? test.SlabThickness : 1.0;
  property->SetColorWindow((test.NegativeWindow ? -2.0 : 2.0) * amplitude * scale);
  property->SetColorLevel(middle * scale);
  if (test.OnVoxelPlane && !test.NanNeighbors && test.NanSlab == 0)
  {
    property->SetColorWindow(1.0);
    property->SetColorLevel(test.Constant ? 65535.5 : 0.5);
  }
  if (test.SetWindow)
  {
    property->SetColorWindow(test.Window);
    property->SetColorLevel(middle + test.LevelOffset);
  }
  if (test.EndpointTable)
  {
    vtkNew<vtkLookupTable> table;
    table->SetNumberOfTableValues(7);
    table->SetRange(0.0, 13.0);
    table->SetHueRange(0.0, 0.66);
    table->SetAboveRangeColor(1.0, 0.0, 1.0, 1.0);
    table->UseAboveRangeColorOn();
    table->Build();
    property->SetLookupTable(table);
    property->UseLookupTableScalarRangeOn();
  }
  if (test.UseTransferFunction)
  {
    // A sawtooth between two colors with a tooth every 16 units, over a range much wider than
    // the image uses. Every pixel lies on a steep segment, where a copy of the function that
    // is not exact shows.
    vtkNew<vtkColorTransferFunction> colors;
    for (int i = 0; i <= 800; ++i)
    {
      const double shade = i % 2 == 0 ? 0.0 : 1.0;
      colors->AddRGBPoint(middle + 8.0 * (i - 400), shade, 0.5 * shade, 1.0 - shade);
    }
    property->SetLookupTable(colors);
  }
  if (test.UseTable)
  {
    vtkNew<vtkLookupTable> table;
    table->SetNumberOfTableValues(64);
    table->SetHueRange(0.0, 0.66);
    table->SetBelowRangeColor(1.0, 0.0, 1.0, 1.0);
    table->UseBelowRangeColorOn();
    table->SetNanColor(0.0, 1.0, 0.0, 1.0);
    table->SetAlpha(test.TableAlpha);
    if (test.TableVectorMode >= 0)
    {
      table->SetVectorMode(test.TableVectorMode);
    }
    table->Build();
    property->SetLookupTable(table);
  }

  vtkNew<vtkRenderer> renderer;
  renderer->SetBackground(Background[0], Background[1], Background[2]);
  renderer->AddViewProp(slice);
  vtkNew<vtkRenderWindow> window;
  window->SetMultiSamples(0);
  window->SetSize(220, 190);
  window->AddRenderer(renderer);

  vtkCamera* camera = renderer->GetActiveCamera();
  camera->ParallelProjectionOn();
  renderer->ResetCamera();
  camera->Azimuth(test.Azimuth);
  camera->Elevation(test.Elevation);
  camera->OrthogonalizeViewUp();
  camera->Roll(test.Roll);
  if (test.OnVoxelPlane)
  {
    // Look along the z axis of the image at the middle of an even plane.
    const int plane = test.Plane >= 0 ? test.Plane : 2 * (dimensions[2] / 4);
    const double index[3] = { 0.5 * (dimensions[0] - 1), 0.5 * (dimensions[1] - 1),
      plane - test.BelowPlane };
    const double above[3] = { index[0], index[1], index[2] + 40.0 };
    const double beside[3] = { index[0], index[1] + 1.0, index[2] };
    double focalPoint[3];
    double position[3];
    double up[3];
    image->TransformContinuousIndexToPhysicalPoint(index, focalPoint);
    image->TransformContinuousIndexToPhysicalPoint(above, position);
    image->TransformContinuousIndexToPhysicalPoint(beside, up);
    vtkMath::Subtract(up, focalPoint, up);
    camera->SetFocalPoint(focalPoint);
    camera->SetPosition(position);
    camera->SetViewUp(up);
    if (test.Planes > 0)
    {
      // The image is long and thin, and seen from its end.
      camera->SetParallelScale(7.0);
    }
  }
  renderer->ResetCameraClippingRange();
  window->Render();

  if (!mapper->GetGPUResliceActive())
  {
    std::cout << "FAILED " << test.Name << ": the image was not sliced on the GPU\n";
    return false;
  }

  if (test.HighContrastSlab)
  {
    // The sum itself, which the filter gives as a number when it leaves the colors to others.
    // The window is then put around it, one unit to a level of gray.
    vtkImageResliceToColors* reslice = mapper->GetImageReslice();
    reslice->BypassOn();
    reslice->UpdateWholeExtent();
    vtkImageData* sums = reslice->GetOutput();
    int extent[6];
    sums->GetExtent(extent);
    const double sum = sums->GetScalarComponentAsDouble(
      (extent[0] + extent[1]) / 2, (extent[2] + extent[3]) / 2, extent[4], 0);
    reslice->BypassOff();
    const int samples = reslice->GetSlabNumberOfSlices();
    if (sum < 30000.0 || samples < 600)
    {
      std::cout << "FAILED " << test.Name << ": a sum of " << sum << " over " << samples
                << " samples does not test what it is meant to\n";
      return false;
    }
    std::cout << test.Name << ": the sum is " << sum << " over " << samples << " samples\n";
    property->SetColorWindow(256.0);
    property->SetColorLevel(sum);
    window->Render();
  }

  Comparison comparison;
  if (test.Interpolation == VTK_NEAREST_INTERPOLATION || (test.SetWindow && test.Window == 0.0))
  {
    // A threshold jumps from one color to the other, as nearest neighbor interpolation does.
    comparison.AllowedOutliers = 0.005;
  }
  else if (test.UseTable || test.UseTransferFunction || test.SlabThickness > 0.0)
  {
    comparison.AllowedOutliers = 0.001;
  }
  return CompareWithCPU(test.Name, window, slice, comparison);
}
}

// The cases come in two groups, each run as a test of its own, so that a slow device stays within
// the time a test is given. See CMakeLists.txt.
int TestWebGPUImageResliceMapperAccuracy(int argc, char* argv[])
{
  std::string group = "sampling";
  for (int i = 1; i + 1 < argc; ++i)
  {
    if (std::string(argv[i]) == "--group")
    {
      group = argv[i + 1];
    }
  }

  std::vector<Case> cases;
  std::string adding = "sampling";
  const auto add = [&cases, &adding](const std::string& name) -> Case&
  {
    cases.emplace_back();
    cases.back().Name = name;
    cases.back().Group = adding;
    return cases.back();
  };

  // Interpolation, on an axis and at an oblique angle.
  for (int interpolation :
    { VTK_NEAREST_INTERPOLATION, VTK_LINEAR_INTERPOLATION, VTK_CUBIC_INTERPOLATION })
  {
    const std::string name = interpolation == VTK_NEAREST_INTERPOLATION
      ? "nearest"
      : (interpolation == VTK_LINEAR_INTERPOLATION ? "linear" : "cubic");
    Case& axial = add(name + ", axial");
    axial.Interpolation = interpolation;
    Case& oblique = add(name + ", oblique");
    oblique.Interpolation = interpolation;
    oblique.Azimuth = 33.0;
    oblique.Elevation = 21.0;
    oblique.Roll = 14.0;
    Case& border = add(name + ", oblique, border");
    border.Interpolation = interpolation;
    border.Azimuth = -52.0;
    border.Elevation = 37.0;
    border.Border = true;
  }

  // Slabs.
  const std::pair<int, const char*> slabTypes[] = { { VTK_IMAGE_SLAB_MIN, "min" },
    { VTK_IMAGE_SLAB_MAX, "max" }, { VTK_IMAGE_SLAB_MEAN, "mean" }, { VTK_IMAGE_SLAB_SUM, "sum" } };
  for (const auto& slabType : slabTypes)
  {
    Case& slab = add(std::string("slab ") + slabType.second + ", oblique");
    slab.SlabThickness = 9.0;
    slab.SlabType = slabType.first;
    slab.Azimuth = 28.0;
    slab.Elevation = -17.0;
    slab.Border = true;
  }
  Case& thick = add("slab mean thicker than the image");
  thick.SlabThickness = 80.0;
  thick.Elevation = 40.0;

  // Scalar types. 16 bit values far from zero with a narrow range are what a half float loses.
  Case& large = add("short, values near 30000");
  large.Offset = 30000.0;
  large.Azimuth = 15.0;
  Case& unsignedShort = add("unsigned short, values near 60000");
  unsignedShort.ScalarType = VTK_UNSIGNED_SHORT;
  unsignedShort.Offset = 60000.0;
  unsignedShort.Elevation = 25.0;
  Case& bytes = add("unsigned char");
  bytes.ScalarType = VTK_UNSIGNED_CHAR;
  bytes.Azimuth = 40.0;
  Case& floats = add("float");
  floats.ScalarType = VTK_FLOAT;
  floats.Azimuth = -20.0;
  floats.Roll = 30.0;
  Case& doubles = add("double");
  doubles.ScalarType = VTK_DOUBLE;
  doubles.Elevation = -30.0;
  Case& integers = add("int");
  integers.ScalarType = VTK_INT;
  integers.Offset = 100000.0;
  integers.Azimuth = 60.0;
  // Beyond 2^24, where a 32 bit float holds every other integer, under a window still wide
  // enough for that.
  Case& largeIntegers = add("int, values beyond 2^24");
  largeIntegers.ScalarType = VTK_INT;
  largeIntegers.Offset = 16777216.0 + 2000.0;
  largeIntegers.Azimuth = -40.0;
  largeIntegers.Elevation = 15.0;

  // Colors.
  adding = "colors";
  Case& table = add("lookup table");
  table.UseTable = true;
  table.Azimuth = 35.0;
  table.Elevation = 12.0;
  Case& tableNearest = add("lookup table, nearest");
  tableNearest.UseTable = true;
  tableNearest.Interpolation = VTK_NEAREST_INTERPOLATION;
  Case& tableNan = add("lookup table, NaN voxels");
  tableNan.ScalarType = VTK_FLOAT;
  tableNan.UseTable = true;
  tableNan.NanVoxels = true;
  tableNan.Interpolation = VTK_NEAREST_INTERPOLATION;
  tableNan.Azimuth = 18.0;
  Case& inverted = add("negative window");
  inverted.NegativeWindow = true;
  inverted.Azimuth = -25.0;
  inverted.Elevation = 10.0;
  Case& onPlane = add("linear, exactly on a voxel plane, narrow window");
  onPlane.ScalarType = VTK_UNSIGNED_SHORT;
  onPlane.OnVoxelPlane = true;
  // 1/65536 of a voxel is the smallest step the CPU tells apart, and at this distance from
  // the first voxel it is also the smallest step a 32 bit float has.
  Case& belowPlane = add("linear, 1/65536 below a voxel plane, narrow window");
  belowPlane.ScalarType = VTK_UNSIGNED_SHORT;
  belowPlane.OnVoxelPlane = true;
  belowPlane.Planes = 132;
  belowPlane.Plane = 130;
  belowPlane.BelowPlane = 1.0 / 65536.0;
  Case& nanNeighbors = add("linear, on finite voxels between planes of NaN");
  nanNeighbors.ScalarType = VTK_FLOAT;
  nanNeighbors.OnVoxelPlane = true;
  nanNeighbors.NanNeighbors = true;
  nanNeighbors.UseTable = true;
  Case& nanNeighborsCubic = add("cubic, on finite voxels between planes of NaN");
  nanNeighborsCubic.ScalarType = VTK_FLOAT;
  nanNeighborsCubic.OnVoxelPlane = true;
  nanNeighborsCubic.NanNeighbors = true;
  nanNeighborsCubic.UseTable = true;
  nanNeighborsCubic.Interpolation = VTK_CUBIC_INTERPOLATION;
  // More samples than a 32 bit float can sum 16 bit values of.
  Case& constantSlab = add("slab mean of a constant image, narrow window");
  constantSlab.ScalarType = VTK_UNSIGNED_SHORT;
  constantSlab.OnVoxelPlane = true;
  constantSlab.Constant = true;
  constantSlab.Planes = 132;
  constantSlab.Plane = 66;
  constantSlab.SlabThickness = 200.0;
  constantSlab.SlabType = VTK_IMAGE_SLAB_MEAN;
  // vtkImageReslice takes a NaN for the smallest and for the largest sample when it comes last,
  // and starts over from the sample that follows one.
  for (const auto& slabType :
    { std::make_pair(VTK_IMAGE_SLAB_MIN, "min"), std::make_pair(VTK_IMAGE_SLAB_MAX, "max") })
  {
    for (int nanSlab = 1; nanSlab <= 2; ++nanSlab)
    {
      Case& nan = add(std::string("slab ") + slabType.second +
        (nanSlab == 1 ? ", NaN at both ends" : ", NaN in the middle"));
      nan.ScalarType = VTK_FLOAT;
      nan.OnVoxelPlane = true;
      nan.NanSlab = nanSlab;
      nan.Planes = 9;
      nan.Plane = 4;
      nan.SlabThickness = 30.0;
      nan.SlabType = slabType.first;
      nan.Interpolation = VTK_NEAREST_INTERPOLATION;
      nan.UseTable = true;
    }
  }
  // Bright planes at the ends of a long slab of zeros: the sum is small next to the sum of the
  // differences from the first sample.
  Case& contrastSlab = add("slab sum of two bright planes, narrow window");
  contrastSlab.ScalarType = VTK_UNSIGNED_SHORT;
  contrastSlab.OnVoxelPlane = true;
  contrastSlab.HighContrastSlab = true;
  contrastSlab.Planes = 700;
  contrastSlab.Plane = 350;
  contrastSlab.SlabThickness = 1400.0;
  contrastSlab.SlabType = VTK_IMAGE_SLAB_SUM;
  Case& endpoint = add("lookup table, value at the end of its range");
  endpoint.ScalarType = VTK_UNSIGNED_CHAR;
  endpoint.EndpointTable = true;
  endpoint.Interpolation = VTK_NEAREST_INTERPOLATION;
  endpoint.Azimuth = 12.0;
  Case& transferFunction = add("color transfer function");
  transferFunction.UseTransferFunction = true;
  transferFunction.Azimuth = 27.0;
  transferFunction.Elevation = -14.0;
  for (int components = 2; components <= 4; ++components)
  {
    Case& multi = add(std::to_string(components) + " components");
    multi.Components = components;
    multi.ScalarType = VTK_UNSIGNED_SHORT;
    multi.Azimuth = 22.0;
    multi.Elevation = 31.0;
    // The table maps the first component, the magnitude, or takes the components for colors.
    for (const auto& vectorMode : { std::make_pair(vtkScalarsToColors::COMPONENT, "component"),
           std::make_pair(vtkScalarsToColors::MAGNITUDE, "magnitude"),
           std::make_pair(vtkScalarsToColors::RGBCOLORS, "colors") })
    {
      Case& mapped =
        add(std::to_string(components) + " components, lookup table, " + vectorMode.second);
      mapped.Components = components;
      mapped.ScalarType = VTK_UNSIGNED_SHORT;
      mapped.UseTable = true;
      mapped.TableVectorMode = vectorMode.first;
      mapped.Azimuth = -18.0;
      mapped.Elevation = 26.0;
      if (vectorMode.first == vtkScalarsToColors::MAGNITUDE)
      {
        // The window goes where the magnitudes are, about the middle times the square root of
        // the number of components.
        const double factor = std::sqrt(static_cast<double>(components));
        mapped.SetWindow = true;
        mapped.Window = 2.0 * Amplitude(VTK_UNSIGNED_SHORT) * factor;
        mapped.LevelOffset = Middle(VTK_UNSIGNED_SHORT, mapped.Offset) * (factor - 1.0);
      }
    }
  }
  Case& tableAlpha = add("lookup table with an alpha of 0.4");
  tableAlpha.UseTable = true;
  tableAlpha.TableAlpha = 0.4;
  tableAlpha.Azimuth = 14.0;

  // Slices aligned with the axes of the image, which vtkImageReslice computes on a path of its
  // own, also when the camera is rolled so that the axes are swapped on the screen.
  adding = "sampling";
  for (int interpolation :
    { VTK_NEAREST_INTERPOLATION, VTK_LINEAR_INTERPOLATION, VTK_CUBIC_INTERPOLATION })
  {
    const std::string name = interpolation == VTK_NEAREST_INTERPOLATION
      ? "nearest"
      : (interpolation == VTK_LINEAR_INTERPOLATION ? "linear" : "cubic");
    Case& aligned = add(name + ", aligned with the image");
    aligned.Interpolation = interpolation;
    aligned.AxisAligned = true;
    Case& rolled = add(name + ", aligned with the image, axes swapped");
    rolled.Interpolation = interpolation;
    rolled.AxisAligned = true;
    rolled.Roll = 90.0;
  }
  Case& single = add("image of a single plane");
  single.Depth = 1;
  // A window of zero is a threshold at the level.
  Case& threshold = add("window of zero");
  threshold.SetWindow = true;
  threshold.Window = 0.0;
  threshold.LevelOffset = 0.5;
  threshold.Azimuth = 20.0;

  bool passed = true;
  bool any = false;
  for (const Case& test : cases)
  {
    if (test.Group != group)
    {
      continue;
    }
    any = true;
    passed &= RunCase(test);
  }
  if (!any)
  {
    std::cout << "FAILED: there is no group of cases named " << group << "\n";
    passed = false;
  }
  return passed ? EXIT_SUCCESS : EXIT_FAILURE;
}
