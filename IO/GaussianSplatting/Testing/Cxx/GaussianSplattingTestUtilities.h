// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#ifndef GaussianSplattingTestUtilities_h
#define GaussianSplattingTestUtilities_h
#include "vtkDataArray.h"
#include "vtkObjectFactory.h"
#include "vtkPointData.h"
#include "vtkPolyData.h"
#include "vtkResourceStream.h"
#include <cmath>
#include <cstdlib>
#include <iostream>

namespace
{
#define CHECK(condition)                                                                           \
  do                                                                                               \
  {                                                                                                \
    if (!(condition))                                                                              \
    {                                                                                              \
      std::cerr << "Line " << __LINE__ << ": check failed: " #condition << std::endl;              \
      return EXIT_FAILURE;                                                                         \
    }                                                                                              \
  } while (false)

// An empty stream that cannot seek, which both readers reject.
class NonSeekableStream : public vtkResourceStream
{
public:
  static NonSeekableStream* New();
  vtkTypeMacro(NonSeekableStream, vtkResourceStream);
  std::size_t Read(void*, std::size_t) override { return 0; }
  bool EndOfStream() override { return true; }

protected:
  NonSeekableStream()
    : vtkResourceStream(false)
  {
  }
};
vtkStandardNewMacro(NonSeekableStream);

/**
 * Validate decoded reader output: the expected point count with no cells,
 * active RGBA colors, linear scales, and WXYZ rotations with the expected names,
 * types, and tuple/component counts. Check finite positions and rotations and
 * finite, positive scales. Require correctly shaped unsigned-char spherical
 * harmonic (SH) arrays through the requested degree and no higher-degree arrays.
 * Return EXIT_FAILURE and report the first failed check; otherwise return
 * EXIT_SUCCESS.
 */
int CheckGaussianArrays(vtkPolyData* output, vtkIdType count, int degree)
{
  CHECK(output->GetNumberOfPoints() == count);
  CHECK(output->GetNumberOfCells() == 0);
  auto* data = output->GetPointData();
  auto* colors = data->GetScalars();
  auto* scales = data->GetArray("scale");
  auto* rotations = data->GetArray("rotation");
  CHECK(colors);
  CHECK(colors == data->GetArray("color"));
  CHECK(colors->GetDataType() == VTK_UNSIGNED_CHAR);
  CHECK(colors->GetNumberOfComponents() == 4);
  CHECK(scales);
  CHECK(scales->GetDataType() == VTK_FLOAT);
  CHECK(scales->GetNumberOfComponents() == 3);
  CHECK(rotations);
  CHECK(rotations->GetDataType() == VTK_FLOAT);
  CHECK(rotations->GetNumberOfComponents() == 4);
  CHECK(colors->GetNumberOfTuples() == count);
  CHECK(scales->GetNumberOfTuples() == count);
  CHECK(rotations->GetNumberOfTuples() == count);
  for (vtkIdType i = 0; i < count; ++i)
  {
    double position[3];
    output->GetPoint(i, position);
    for (int c = 0; c < 3; ++c)
    {
      CHECK(std::isfinite(position[c]));
      CHECK(std::isfinite(scales->GetComponent(i, c)));
      CHECK(scales->GetComponent(i, c) > 0);
    }
    for (int c = 0; c < 4; ++c)
    {
      CHECK(std::isfinite(rotations->GetComponent(i, c)));
    }
  }
  const char* names[] = { "sh_degree_1", "sh_degree_2", "sh_degree_3" };
  for (int band = 1; band <= 3; ++band)
  {
    auto* array = data->GetArray(names[band - 1]);
    if (band <= degree)
    {
      CHECK(array != nullptr);
      CHECK(array->GetDataType() == VTK_UNSIGNED_CHAR);
      CHECK(array->GetNumberOfComponents() == 3 * (2 * band + 1));
      CHECK(array->GetNumberOfTuples() == count);
    }
    else
    {
      CHECK(array == nullptr);
    }
  }
  return EXIT_SUCCESS;
}
}
#undef CHECK

#endif
