// SPDX-FileCopyrightText: Copyright (c) 2019-2021 Kitware SAS
// SPDX-FileCopyrightText: Copyright (c) 2021-2025 Michael Migliore, Mathieu Westphal
// SPDX-FileCopyrightText: Copyright (c) 2025 F3D-APP Foundation
// SPDX-License-Identifier: BSD-3-Clause
#include "vtkSplatReader.h"

#include "vtkByteSwap.h"
#include "vtkErrorCode.h"
#include "vtkFileResourceStream.h"
#include "vtkFloatArray.h"
#include "vtkInformationVector.h"
#include "vtkNew.h"
#include "vtkObjectFactory.h"
#include "vtkPointData.h"
#include "vtkPoints.h"
#include "vtkPolyData.h"
#include "vtkResourceStream.h"
#include "vtkUnsignedCharArray.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <limits>
#include <vector>

VTK_ABI_NAMESPACE_BEGIN
namespace
{
// A .splat record contains six little-endian floats followed by RGBA and a
// quantized WXYZ quaternion. The format has no header or identifying signature.
struct Splat
{
  float Position[3];
  float Scale[3];
  unsigned char Color[4];
  unsigned char Rotation[4];
};
static_assert(sizeof(Splat) == 32);

// Records decoded per stream read.
constexpr vtkIdType BlockSize = 4096;

// Read up to count records, retrying short reads; return the number of complete records.
vtkIdType ReadSplats(vtkResourceStream* stream, Splat* splats, vtkIdType count)
{
  const std::size_t bytes = static_cast<std::size_t>(count) * sizeof(Splat);
  auto* data = reinterpret_cast<unsigned char*>(splats);
  std::size_t total = 0;
  while (total < bytes)
  {
    const std::size_t read = stream->Read(data + total, bytes - total);
    if (read == 0)
    {
      break;
    }
    total += read;
  }
  const vtkIdType complete = static_cast<vtkIdType>(total / sizeof(Splat));
  for (vtkIdType i = 0; i < complete; ++i)
  {
    vtkByteSwap::Swap4LERange(splats[i].Position, 3);
    vtkByteSwap::Swap4LERange(splats[i].Scale, 3);
  }
  return complete;
}

// A finite position and finite, positive scales.
bool IsValidSplat(const Splat& splat)
{
  return std::all_of(std::begin(splat.Position), std::end(splat.Position),
           [](float value) { return std::isfinite(value); }) &&
    std::all_of(std::begin(splat.Scale), std::end(splat.Scale),
      [](float value) { return std::isfinite(value) && value > 0; });
}
}

vtkStandardNewMacro(vtkSplatReader);

//------------------------------------------------------------------------------
vtkSplatReader::vtkSplatReader()
{
  this->SetNumberOfInputPorts(0);
}

//------------------------------------------------------------------------------
int vtkSplatReader::RequestData(
  vtkInformation*, vtkInformationVector**, vtkInformationVector* outputVector)
{
  vtkPolyData* output = vtkPolyData::GetData(outputVector);
  output->Initialize();
  this->SetErrorCode(vtkErrorCode::NoError);
  vtkSmartPointer<vtkResourceStream> stream = this->Stream;
  if (!stream)
  {
    if (!this->FileName)
    {
      this->SetErrorCode(vtkErrorCode::NoFileNameError);
      vtkErrorMacro("No file name or stream specified.");
      return 0;
    }
    vtkNew<vtkFileResourceStream> file;
    if (!file->Open(this->FileName))
    {
      this->SetErrorCode(vtkErrorCode::CannotOpenFileError);
      vtkErrorMacro("Cannot open file: " << this->FileName);
      return 0;
    }
    stream = file;
  }
  if (!stream->SupportSeek())
  {
    this->SetErrorCode(vtkErrorCode::CannotOpenFileError);
    vtkErrorMacro("The SPLAT reader requires a seekable stream.");
    return 0;
  }
  const auto length = stream->Seek(0, vtkResourceStream::SeekDirection::End);
  if (length <= 0 || length % sizeof(Splat) != 0 ||
    static_cast<vtkTypeUInt64>(length / sizeof(Splat)) >
      static_cast<vtkTypeUInt64>(std::numeric_limits<vtkIdType>::max() / 4))
  {
    this->SetErrorCode(vtkErrorCode::FileFormatError);
    vtkErrorMacro("Invalid SPLAT size: expected a nonempty sequence of 32-byte records.");
    return 0;
  }
  const vtkIdType numberOfSplats = static_cast<vtkIdType>(length / sizeof(Splat));
  stream->Seek(0, vtkResourceStream::SeekDirection::Begin);
  vtkNew<vtkFloatArray> positions;
  positions->SetName("position");
  positions->SetNumberOfComponents(3);
  positions->SetNumberOfTuples(numberOfSplats);
  vtkNew<vtkFloatArray> scales;
  scales->SetName("scale");
  scales->SetNumberOfComponents(3);
  scales->SetNumberOfTuples(numberOfSplats);
  vtkNew<vtkUnsignedCharArray> colors;
  colors->SetName("color");
  colors->SetNumberOfComponents(4);
  colors->SetNumberOfTuples(numberOfSplats);
  vtkNew<vtkFloatArray> rotations;
  rotations->SetName("rotation");
  rotations->SetNumberOfComponents(4);
  rotations->SetNumberOfTuples(numberOfSplats);
  // Trained scenes can contain a few degenerate splats; keep them as read.
  vtkIdType numberOfInvalidSplats = 0;
  std::vector<Splat> block(static_cast<std::size_t>(std::min(BlockSize, numberOfSplats)));
  for (vtkIdType first = 0; first < numberOfSplats; first += BlockSize)
  {
    const vtkIdType count = std::min(BlockSize, numberOfSplats - first);
    const vtkIdType read = ReadSplats(stream, block.data(), count);
    if (read != count)
    {
      this->SetErrorCode(vtkErrorCode::PrematureEndOfFileError);
      vtkErrorMacro("Truncated SPLAT record at point " << first + read);
      return 0;
    }
    for (vtkIdType j = 0; j < count; ++j)
    {
      const Splat& splat = block[j];
      const vtkIdType i = first + j;
      if (!IsValidSplat(splat))
      {
        ++numberOfInvalidSplats;
      }
      positions->SetTypedTuple(i, splat.Position);
      scales->SetTypedTuple(i, splat.Scale);
      colors->SetTypedTuple(i, splat.Color);
      for (int c = 0; c < 4; ++c)
      {
        rotations->SetTypedComponent(i, c, (static_cast<float>(splat.Rotation[c]) - 128.f) / 128.f);
      }
    }
  }
  if (numberOfInvalidSplats > 0)
  {
    vtkWarningMacro(<< numberOfInvalidSplats << " of " << numberOfSplats
                    << " SPLAT records have a non-finite position or a non-positive scale.");
  }
  vtkNew<vtkPoints> points;
  points->SetData(positions);
  output->SetPoints(points);
  output->GetPointData()->SetScalars(colors);
  output->GetPointData()->AddArray(scales);
  output->GetPointData()->AddArray(rotations);
  return 1;
}

//------------------------------------------------------------------------------
bool vtkSplatReader::CanReadFile(const char* filename)
{
  vtkNew<vtkFileResourceStream> stream;
  return stream->Open(filename) && vtkSplatReader::CanReadFile(stream);
}

//------------------------------------------------------------------------------
bool vtkSplatReader::CanReadFile(vtkResourceStream* stream)
{
  if (!stream || !stream->SupportSeek())
  {
    return false;
  }
  const auto originalPosition = stream->Tell();
  const auto length = stream->Seek(0, vtkResourceStream::SeekDirection::End);
  stream->Seek(0, vtkResourceStream::SeekDirection::Begin);
  Splat splat;
  const bool readable = length > 0 && length % sizeof(Splat) == 0 &&
    ReadSplats(stream, &splat, 1) == 1 && IsValidSplat(splat);
  stream->Seek(originalPosition, vtkResourceStream::SeekDirection::Begin);
  return readable;
}
VTK_ABI_NAMESPACE_END
