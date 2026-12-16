// SPDX-FileCopyrightText: Copyright (c) 2019-2021 Kitware SAS
// SPDX-FileCopyrightText: Copyright (c) 2021-2025 Michael Migliore, Mathieu Westphal
// SPDX-FileCopyrightText: Copyright (c) 2025 F3D-APP Foundation
// SPDX-License-Identifier: BSD-3-Clause
#include "vtkSPZReader.h"

#include "vtkByteSwap.h"
#include "vtkErrorCode.h"
#include "vtkFileResourceStream.h"
#include "vtkFloatArray.h"
#include "vtkInformationVector.h"
#include "vtkMath.h"
#include "vtkNew.h"
#include "vtkObjectFactory.h"
#include "vtkPointData.h"
#include "vtkPoints.h"
#include "vtkPolyData.h"
#include "vtkResourceStream.h"
#include "vtkStringFormatter.h"
#include "vtkUnsignedCharArray.h"
#include "vtk_zlib.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <new>
#include <string>
#include <vector>

VTK_ABI_NAMESPACE_BEGIN
namespace
{
//----------------------------------------------------------------------------
// Inflates a gzip stream in steps, so the SPZ header can bound the output size.
class GzipInflater
{
public:
  enum class Status
  {
    Full,
    End,
    Error,
    OutOfMemory
  };

  explicit GzipInflater(const std::vector<unsigned char>& compressed)
  {
    this->Stream.next_in = const_cast<Bytef*>(compressed.data());
    this->Stream.avail_in = static_cast<unsigned int>(compressed.size());
    this->Initialized = inflateInit2(&this->Stream, 16 | MAX_WBITS) == Z_OK;
  }

  ~GzipInflater()
  {
    if (this->Initialized)
    {
      inflateEnd(&this->Stream);
    }
  }

  GzipInflater(const GzipInflater&) = delete;
  GzipInflater& operator=(const GzipInflater&) = delete;

  // Append to out until the stream ends (End) or out holds maxSize bytes (Full).
  Status Inflate(std::vector<unsigned char>& out, size_t maxSize)
  {
    if (!this->Initialized)
    {
      return Status::Error;
    }
    std::array<unsigned char, 8192> buffer;
    while (out.size() < maxSize)
    {
      const size_t room = std::min(buffer.size(), maxSize - out.size());
      this->Stream.next_out = buffer.data();
      this->Stream.avail_out = static_cast<unsigned int>(room);
      const int res = inflate(&this->Stream, Z_NO_FLUSH);
      if (res != Z_OK && res != Z_STREAM_END)
      {
        return Status::Error;
      }
      try
      {
        out.insert(out.end(), buffer.data(), buffer.data() + room - this->Stream.avail_out);
      }
      catch (const std::bad_alloc&)
      {
        return Status::OutOfMemory;
      }
      if (res == Z_STREAM_END)
      {
        return Status::End;
      }
    }
    return Status::Full;
  }

private:
  z_stream Stream = {};
  bool Initialized = false;
};

//----------------------------------------------------------------------------
struct Header
{
  uint32_t magic;
  uint32_t version;
  uint32_t numPoints;
  uint8_t shDegree;
  uint8_t fractionalBits;
  uint8_t flags;
  uint8_t reserved;
};

//----------------------------------------------------------------------------
// Decode the header from the first sizeof(Header) bytes of the inflated data.
Header DecodeHeader(const std::vector<unsigned char>& data)
{
  static_assert(sizeof(Header) == 16);
  Header header;
  std::memcpy(&header, data.data(), sizeof(Header));
  vtkByteSwap::Swap4LE(&header.magic);
  vtkByteSwap::Swap4LE(&header.version);
  vtkByteSwap::Swap4LE(&header.numPoints);
  return header;
}

//----------------------------------------------------------------------------
bool HasSPZMagic(const Header& header)
{
  return header.magic == 0x5053474e; // "NGSP"
}

//----------------------------------------------------------------------------
bool HasSupportedVersion(const Header& header)
{
  return header.version == 2 || header.version == 3;
}

//----------------------------------------------------------------------------
// Read up to size bytes, retrying short reads; return the number of bytes read.
size_t ReadBytes(vtkResourceStream* stream, unsigned char* data, size_t size)
{
  size_t total = 0;
  while (total < size)
  {
    const size_t read = stream->Read(data + total, size - total);
    if (read == 0)
    {
      break;
    }
    total += read;
  }
  return total;
}

//----------------------------------------------------------------------------
struct PackedCoordinate
{
  uint8_t packed[3]; // 24-bits

  float decode(float scale) const
  {
    int32_t fixed32 = packed[0];
    fixed32 |= packed[1] << 8;
    fixed32 |= packed[2] << 16;
    if (fixed32 & 0x800000)
    {
      fixed32 -= 1 << 24; // Sign-extend the 24-bit coordinate.
    }
    return static_cast<float>(fixed32) * scale;
  }
};

//----------------------------------------------------------------------------
struct ColorChannel
{
  uint8_t channel;

  uint8_t decode() const
  {
    constexpr float colorScale = 0.15f;
    // Degree-zero spherical harmonic normalization, Y_0^0 = 1/sqrt(4*pi).
    const float SH_C0 = static_cast<float>(1.0 / std::sqrt(4.0 * vtkMath::Pi()));

    float fcolor = ((channel / 255.0f) - 0.5f) / colorScale;
    fcolor = std::clamp(fcolor * SH_C0 + 0.5f, 0.0f, 1.0f);

    return static_cast<uint8_t>(fcolor * 255.0f);
  }
};

//----------------------------------------------------------------------------
struct LogScale
{
  uint8_t scale;

  float decode() const { return std::exp((scale / 16.0f - 10.0f)); }
};

//----------------------------------------------------------------------------
struct PackedRotationV2
{
  uint8_t packed[3]; // 24-bits

  std::array<float, 4> decode() const
  {
    float xyz[3] = { static_cast<float>(packed[0]) / 127.5f - 1.f,
      static_cast<float>(packed[1]) / 127.5f - 1.f, static_cast<float>(packed[2]) / 127.5f - 1.f };

    const float w = std::sqrt(std::max(0.0f, 1.0f - vtkMath::Dot(xyz, xyz)));

    return { w, xyz[0], xyz[1], xyz[2] };
  }
};

//----------------------------------------------------------------------------
struct PackedRotationV3
{
  uint8_t packed[4]; // 32-bits

  std::array<float, 4> decode() const
  {
    float rotation[4];
    const float sqrt12 = 1.0f / std::sqrt(2.0f);
    constexpr uint32_t compMask = (1u << 9u) - 1u;

    uint32_t comp = static_cast<uint32_t>(packed[0]) | (static_cast<uint32_t>(packed[1]) << 8) |
      (static_cast<uint32_t>(packed[2]) << 16) | (static_cast<uint32_t>(packed[3]) << 24);

    const int largestCompIndex = comp >> 30;
    float sumSquares = 0;
    for (int i = 3; i >= 0; --i)
    {
      if (i != largestCompIndex)
      {
        const float mag = comp & compMask;
        const uint32_t isNegative = (comp >> 9u) & 0x1u;
        comp = comp >> 10u;
        rotation[i] = sqrt12 * (mag / static_cast<float>(compMask));
        if (isNegative == 1)
        {
          rotation[i] = -rotation[i];
        }
        sumSquares += rotation[i] * rotation[i];
      }
    }
    rotation[largestCompIndex] = std::sqrt(std::max(0.0f, 1.0f - sumSquares));

    // SPZ v3 indexes the packed components as XYZW; expose WXYZ like v2.
    return { rotation[3], rotation[0], rotation[1], rotation[2] };
  }
};

//----------------------------------------------------------------------------
// Store one RGB-interleaved tuple per Gaussian and degree, ordered by m=-l..l.
template <int Degree>
void AddSphericalHarmonics(vtkIdType nbSplats, const unsigned char* buffer, vtkPointData* pointData)
{
  constexpr int stride = 3 * Degree * (Degree + 2);
  for (int degree = 1; degree <= Degree; ++degree)
  {
    const int components = 3 * (2 * degree + 1);
    const int offset = 3 * (degree * degree - 1);
    vtkNew<vtkUnsignedCharArray> array;
    array->SetName((std::string("sh_degree_") + vtk::to_string(degree)).c_str());
    array->SetNumberOfComponents(components);
    array->SetNumberOfTuples(nbSplats);
    for (vtkIdType id = 0; id < nbSplats; ++id)
    {
      array->SetTypedTuple(id, buffer + static_cast<size_t>(id) * stride + offset);
    }
    pointData->AddArray(array);
  }
}
}

//----------------------------------------------------------------------------
vtkStandardNewMacro(vtkSPZReader);

//----------------------------------------------------------------------------
int vtkSPZReader::RequestData(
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
    vtkErrorMacro("The SPZ reader requires a seekable stream.");
    return 0;
  }
  const auto length = stream->Seek(0, vtkResourceStream::SeekDirection::End);
  // A gzip member needs a header and trailer; zlib's input count is an unsigned int.
  if (length < 18 || static_cast<vtkTypeUInt64>(length) > std::numeric_limits<unsigned int>::max())
  {
    this->SetErrorCode(vtkErrorCode::FileFormatError);
    vtkErrorMacro("Invalid GZIP file size.");
    return 0;
  }
  stream->Seek(0, vtkResourceStream::SeekDirection::Begin);
  std::vector<unsigned char> compressed(static_cast<size_t>(length));
  if (ReadBytes(stream, compressed.data(), compressed.size()) != compressed.size())
  {
    this->SetErrorCode(vtkErrorCode::PrematureEndOfFileError);
    vtkErrorMacro("Truncated GZIP file.");
    return 0;
  }
  std::vector<unsigned char> uncompressed;
  GzipInflater inflater(compressed);
  // Inflate only the header first; it bounds how much the payload may inflate.
  auto status = inflater.Inflate(uncompressed, sizeof(Header));
  if (status == GzipInflater::Status::Error || status == GzipInflater::Status::OutOfMemory)
  {
    this->SetErrorCode(vtkErrorCode::FileFormatError);
    vtkErrorMacro("Invalid GZIP file");
    return 0;
  }
  if (uncompressed.size() < sizeof(Header))
  {
    this->SetErrorCode(vtkErrorCode::PrematureEndOfFileError);
    vtkErrorMacro("Truncated SPZ header.");
    return 0;
  }
  const Header decodedHeader = DecodeHeader(uncompressed);
  const Header* header = &decodedHeader;
  if (!HasSPZMagic(*header))
  {
    this->SetErrorCode(vtkErrorCode::UnrecognizedFileTypeError);
    vtkErrorMacro("Incompatible SPZ header");
    return 0;
  }
  if (!HasSupportedVersion(*header))
  {
    this->SetErrorCode(vtkErrorCode::FileFormatError);
    vtkErrorMacro("Incompatible SPZ version. Only 2 and 3 are supported");
    return 0;
  }
  if (header->shDegree > 3 || header->fractionalBits > 24)
  {
    this->SetErrorCode(vtkErrorCode::FileFormatError);
    vtkErrorMacro("Invalid SPZ SH degree or fractional-bit count.");
    return 0;
  }
  // v2 stores three rotation bytes per Gaussian; v3 stores four. SH data
  // follows the complete rotation block, so its offset depends on the version.
  const uint64_t count = header->numPoints;
  const uint64_t rotationBytes = header->version == 2 ? 3 : 4;
  const uint64_t shOffset = 16 + (9 + 4 + 3 + rotationBytes) * count;
  const uint64_t shComponents = 3 * header->shDegree * (header->shDegree + 2);
  const uint64_t expectedSize = shOffset + shComponents * count;
  // The widest output array: RGBA and quaternions have 4 components, SH degree l has 3 * (2l + 1).
  const uint64_t maxComponents = std::max(4, 3 * (2 * header->shDegree + 1));
  if (count > static_cast<uint64_t>(std::numeric_limits<vtkIdType>::max()) / maxComponents ||
    expectedSize >= std::numeric_limits<size_t>::max())
  {
    this->SetErrorCode(vtkErrorCode::FileFormatError);
    vtkErrorMacro("Invalid SPZ payload size.");
    return 0;
  }
  if (status == GzipInflater::Status::Full)
  {
    // Allow one extra byte so that a payload longer than expected is detected.
    status = inflater.Inflate(uncompressed, static_cast<size_t>(expectedSize) + 1);
    if (status == GzipInflater::Status::Error)
    {
      this->SetErrorCode(vtkErrorCode::FileFormatError);
      vtkErrorMacro("Invalid GZIP file");
      return 0;
    }
    if (status == GzipInflater::Status::OutOfMemory)
    {
      this->SetErrorCode(vtkErrorCode::UnknownError);
      vtkErrorMacro("Not enough memory to decompress the SPZ payload.");
      return 0;
    }
  }
  if (status != GzipInflater::Status::End || expectedSize != uncompressed.size())
  {
    this->SetErrorCode(vtkErrorCode::FileFormatError);
    vtkErrorMacro("Invalid SPZ payload size.");
    return 0;
  }
  const vtkIdType nbSplats = static_cast<vtkIdType>(count);
  // Byte offsets can exceed a 32-bit vtkIdType.
  const size_t splatCount = static_cast<size_t>(count);
  vtkNew<vtkPoints> points;
  vtkNew<vtkFloatArray> positionArray;
  positionArray->SetNumberOfComponents(3);
  positionArray->SetNumberOfTuples(nbSplats);
  positionArray->SetName("position");

  // position is stored just after the 16-bytes header
  const PackedCoordinate* position = reinterpret_cast<PackedCoordinate*>(uncompressed.data() + 16);

  const float positionScale = std::ldexp(1.0f, -static_cast<int>(header->fractionalBits));

  for (vtkIdType splatIndex = 0; splatIndex < static_cast<vtkIdType>(nbSplats); splatIndex++)
  {
    for (int c = 0; c < 3; c++)
    {
      positionArray->SetTypedComponent(splatIndex, c, (position++)->decode(positionScale));
    }
  }

  points->SetData(positionArray);

  vtkNew<vtkUnsignedCharArray> colorArray;
  colorArray->SetNumberOfComponents(4);
  colorArray->SetNumberOfTuples(nbSplats);
  colorArray->SetName("color");

  // alpha is stored just after the 16-bytes header and the positions
  const unsigned char* alpha = uncompressed.data() + 16 + 9 * splatCount;

  // color is stored just after the 16-bytes header and alphas
  const ColorChannel* color =
    reinterpret_cast<ColorChannel*>(uncompressed.data() + 16 + (9 + 1) * splatCount);

  for (vtkIdType splatIndex = 0; splatIndex < static_cast<vtkIdType>(nbSplats); splatIndex++)
  {
    for (int c = 0; c < 3; c++)
    {
      colorArray->SetTypedComponent(splatIndex, c, (color++)->decode());
    }

    colorArray->SetTypedComponent(splatIndex, 3, *alpha++);
  }

  vtkNew<vtkFloatArray> scaleArray;
  scaleArray->SetNumberOfComponents(3);
  scaleArray->SetNumberOfTuples(nbSplats);
  scaleArray->SetName("scale");

  // scale is stored just after the 16-bytes header, positions, colors and alphas
  const LogScale* scale =
    reinterpret_cast<LogScale*>(uncompressed.data() + 16 + (9 + 4) * splatCount);

  for (vtkIdType splatIndex = 0; splatIndex < static_cast<vtkIdType>(nbSplats); splatIndex++)
  {
    for (int c = 0; c < 3; c++)
    {
      scaleArray->SetTypedComponent(splatIndex, c, (scale++)->decode());
    }
  }

  vtkNew<vtkFloatArray> rotationArray;
  rotationArray->SetNumberOfComponents(4);
  rotationArray->SetNumberOfTuples(nbSplats);
  rotationArray->SetName("rotation");

  // rotation is stored just after the 16-bytes header, positions, colors, alphas and scales
  const size_t rotationShift = 16 + (9 + 4 + 3) * splatCount;

  if (header->version == 2)
  {
    const PackedRotationV2* rotation =
      reinterpret_cast<PackedRotationV2*>(uncompressed.data() + rotationShift);
    for (vtkIdType splatIndex = 0; splatIndex < static_cast<vtkIdType>(nbSplats); splatIndex++)
    {
      rotationArray->SetTypedTuple(splatIndex, (rotation++)->decode().data());
    }
  }
  else if (header->version == 3)
  {
    const PackedRotationV3* rotation =
      reinterpret_cast<PackedRotationV3*>(uncompressed.data() + rotationShift);
    for (vtkIdType splatIndex = 0; splatIndex < static_cast<vtkIdType>(nbSplats); splatIndex++)
    {
      rotationArray->SetTypedTuple(splatIndex, (rotation++)->decode().data());
    }
  }

  output->GetPointData()->SetScalars(colorArray);
  output->GetPointData()->AddArray(scaleArray);
  output->GetPointData()->AddArray(rotationArray);

  switch (header->shDegree)
  {
    case 1:
      AddSphericalHarmonics<1>(nbSplats, uncompressed.data() + shOffset, output->GetPointData());
      break;
    case 2:
      AddSphericalHarmonics<2>(nbSplats, uncompressed.data() + shOffset, output->GetPointData());
      break;
    case 3:
      AddSphericalHarmonics<3>(nbSplats, uncompressed.data() + shOffset, output->GetPointData());
      break;
    default: // nothing to add
      break;
  }

  output->SetPoints(points);
  return 1;
}

//------------------------------------------------------------------------------
bool vtkSPZReader::CanReadFile(const char* filename)
{
  vtkNew<vtkFileResourceStream> stream;
  return stream->Open(filename) && vtkSPZReader::CanReadFile(stream);
}

//------------------------------------------------------------------------------
bool vtkSPZReader::CanReadFile(vtkResourceStream* stream)
{
  if (!stream || !stream->SupportSeek())
  {
    return false;
  }
  const auto originalPosition = stream->Tell();
  stream->Seek(0, vtkResourceStream::SeekDirection::Begin);
  // Enough compressed data to inflate the SPZ header, even after a long gzip header.
  std::vector<unsigned char> compressed(4096);
  compressed.resize(ReadBytes(stream, compressed.data(), compressed.size()));
  stream->Seek(originalPosition, vtkResourceStream::SeekDirection::Begin);

  std::vector<unsigned char> uncompressed;
  GzipInflater inflater(compressed);
  inflater.Inflate(uncompressed, sizeof(Header));
  if (uncompressed.size() < sizeof(Header))
  {
    return false;
  }
  const Header header = DecodeHeader(uncompressed);
  return HasSPZMagic(header) && HasSupportedVersion(header);
}
VTK_ABI_NAMESPACE_END
