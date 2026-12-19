// SPDX-FileCopyrightText: Copyright (c) 2019-2021 Kitware SAS
// SPDX-FileCopyrightText: Copyright (c) 2021-2025 Michael Migliore, Mathieu Westphal
// SPDX-FileCopyrightText: Copyright (c) 2025 F3D-APP Foundation
// SPDX-License-Identifier: BSD-3-Clause
#include "GaussianSplattingTestUtilities.h"
#include "vtkCommand.h"
#include "vtkErrorCode.h"
#include "vtkExecutive.h"
#include "vtkFileResourceStream.h"
#include "vtkMemoryResourceStream.h"
#include "vtkNew.h"
#include "vtkObjectFactory.h"
#include "vtkSPZReader.h"
#include "vtkTestErrorObserver.h"
#include "vtkTestUtilities.h"
#include "vtk_zlib.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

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

// A seekable stream that returns at most ChunkSize bytes per read.
class ChunkedStream : public vtkMemoryResourceStream
{
public:
  static ChunkedStream* New();
  vtkTypeMacro(ChunkedStream, vtkMemoryResourceStream);
  std::size_t Read(void* buffer, std::size_t bytes) override
  {
    return this->Superclass::Read(buffer, std::min(bytes, this->ChunkSize));
  }

  std::size_t ChunkSize = 1;
};
vtkStandardNewMacro(ChunkedStream);

std::vector<unsigned char> Gzip(const std::vector<unsigned char>& input)
{
  z_stream stream = {};
  if (deflateInit2(
        &stream, Z_DEFAULT_COMPRESSION, Z_DEFLATED, MAX_WBITS + 16, 8, Z_DEFAULT_STRATEGY) != Z_OK)
  {
    return {};
  }
  std::vector<unsigned char> compressed(compressBound(static_cast<uLong>(input.size())) + 32);
  stream.next_in = const_cast<unsigned char*>(input.data());
  stream.avail_in = static_cast<unsigned int>(input.size());
  stream.next_out = compressed.data();
  stream.avail_out = static_cast<unsigned int>(compressed.size());
  const int result = deflate(&stream, Z_FINISH);
  compressed.resize(stream.total_out);
  deflateEnd(&stream);
  return result == Z_STREAM_END ? compressed : std::vector<unsigned char>{};
}

// One degree-zero v3 Gaussian: header (16 bytes), XYZ (9), opacity (1), RGB (3),
// scales (3), and packed quaternion (4).
std::vector<unsigned char> MakeVersion3Payload(uint32_t rotation)
{
  std::vector<unsigned char> payload(36, 0);
  payload[0] = 'N';
  payload[1] = 'G';
  payload[2] = 'S';
  payload[3] = 'P';
  payload[4] = 3;
  payload[8] = 1;
  payload[13] = 12;
  for (int byte = 0; byte < 4; ++byte)
  {
    payload[32 + byte] = static_cast<unsigned char>(rotation >> (8 * byte));
  }
  return payload;
}

/**
 * Read SPZ versions 2 and 3 and SH degrees 0-3 through streams and filenames.
 * Validate decoded arrays and known point/SH values, stream precedence, and
 * preservation of the stream position when probing.
 */
int TestFileAndStreamInput(int argc, char* argv[])
{
  CHECK(!vtkSPZReader::CanReadFile(static_cast<vtkResourceStream*>(nullptr)));
  CHECK(!vtkSPZReader::CanReadFile(static_cast<const char*>(nullptr)));
  CHECK(!vtkSPZReader::CanReadFile("does-not-exist.spz"));
  vtkNew<vtkSPZReader> reader;
  vtkNew<vtkFileResourceStream> stream;
  const char* files[] = { "hornedlizard_small_d0.spz", "hornedlizard_small_d1.spz",
    "hornedlizard_small_d2.spz", "hornedlizard_small_d3.spz", "bonsai.spz" };
  for (int index = 0; index < static_cast<int>(std::size(files)); ++index)
  {
    const bool version3 = index == 4;
    const int degree = version3 ? 3 : index;
    const vtkIdType count = version3 ? 2655 : 13296;
    const std::string relative = std::string("Data/GaussianSplatting/") + files[index];
    auto name =
      std::unique_ptr<char[]>(vtkTestUtilities::ExpandDataFileName(argc, argv, relative.c_str()));
    CHECK(stream->Open(name.get()));
    stream->Seek(7, vtkResourceStream::SeekDirection::Begin);
    CHECK(vtkSPZReader::CanReadFile(stream));
    CHECK(stream->Tell() == 7);
    CHECK(vtkSPZReader::CanReadFile(name.get()));
    reader->SetStream(stream);
    reader->SetFileName("does-not-exist.spz");
    reader->Modified();
    reader->Update();
    CHECK(CheckGaussianArrays(reader->GetOutput(), count, degree) == EXIT_SUCCESS);
    double position[3];
    reader->GetOutput()->GetPoint(0, position);
    const double expected[] = { version3 ? 0.660400390625 : 0.736083984375,
      version3 ? 1.476318359375 : -0.10595703125, version3 ? 0.700927734375 : 0.3349609375 };
    for (int c = 0; c < 3; ++c)
    {
      CHECK(position[c] == expected[c]);
    }
    if (degree)
    {
      // In v3, SH data starts after four rotation bytes per Gaussian, not three.
      auto* sh = reader->GetOutput()->GetPointData()->GetArray("sh_degree_1");
      const char* lastName = "sh_degree_3";
      if (degree == 1)
      {
        lastName = "sh_degree_1";
      }
      else if (degree == 2)
      {
        lastName = "sh_degree_2";
      }
      auto* lastSH = reader->GetOutput()->GetPointData()->GetArray(lastName);
      const int firstSH[] = { version3 ? 128 : 136, version3 ? 136 : 128, 136 };
      for (int c = 0; c < 3; ++c)
      {
        CHECK(sh->GetComponent(0, c) == firstSH[c]);
        CHECK(lastSH->GetComponent(0, 6 * degree + c) == (degree == 1 ? 136 : 128));
      }
    }
    reader->SetStream(nullptr);
    reader->SetFileName(name.get());
    reader->Update();
    CHECK(CheckGaussianArrays(reader->GetOutput(), count, degree) == EXIT_SUCCESS);
  }
  return EXIT_SUCCESS;
}

/**
 * Reject malformed files, missing filenames, and non-seekable streams, setting the
 * matching error code and preserving empty output.
 */
int TestInvalidFiles(int argc, char* argv[])
{
  vtkNew<vtkSPZReader> reader;
  vtkNew<vtkFileResourceStream> stream;
  vtkNew<vtkTest::ErrorObserver> errors;
  vtkNew<vtkTest::ErrorObserver> executiveErrors;
  reader->AddObserver(vtkCommand::ErrorEvent, errors);
  reader->GetExecutive()->AddObserver(vtkCommand::ErrorEvent, executiveErrors);
  const char* badFiles[] = { "invalid_spz_gzip_truncated.spz", "invalid_spz_gzip_corrupted.spz",
    "invalid_spz_magic.spz", "invalid_spz_version.spz", "invalid.splat", "empty.splat" };
  const char* messages[] = { "Invalid GZIP file", "Invalid GZIP file", "Incompatible SPZ header",
    "Incompatible SPZ version", "Invalid GZIP file size", "Invalid GZIP file size" };
  const unsigned long codes[] = { vtkErrorCode::FileFormatError, vtkErrorCode::FileFormatError,
    vtkErrorCode::UnrecognizedFileTypeError, vtkErrorCode::FileFormatError,
    vtkErrorCode::FileFormatError, vtkErrorCode::FileFormatError };
  for (int i = 0; i < static_cast<int>(std::size(badFiles)); ++i)
  {
    const std::string relative = std::string("Data/GaussianSplatting/") + badFiles[i];
    auto name =
      std::unique_ptr<char[]>(vtkTestUtilities::ExpandDataFileName(argc, argv, relative.c_str()));
    CHECK(stream->Open(name.get()));
    CHECK(!vtkSPZReader::CanReadFile(stream));
    CHECK(!vtkSPZReader::CanReadFile(name.get()));
    reader->SetFileName(name.get());
    reader->Update();
    CHECK(errors->CheckErrorMessage(messages[i]) == 0);
    CHECK(reader->GetErrorCode() == codes[i]);
    CHECK(reader->GetOutput()->GetNumberOfPoints() == 0);
  }
  reader->SetFileName("does-not-exist.spz");
  reader->Update();
  CHECK(errors->CheckErrorMessage("Cannot open file") == 0);
  CHECK(reader->GetErrorCode() == vtkErrorCode::CannotOpenFileError);
  reader->SetFileName(nullptr);
  reader->Update();
  CHECK(errors->CheckErrorMessage("No file name or stream") == 0);
  CHECK(reader->GetErrorCode() == vtkErrorCode::NoFileNameError);
  vtkNew<NonSeekableStream> nonSeekable;
  CHECK(!vtkSPZReader::CanReadFile(nonSeekable));
  reader->SetStream(nonSeekable);
  reader->Update();
  CHECK(errors->CheckErrorMessage("requires a seekable stream") == 0);
  CHECK(reader->GetErrorCode() == vtkErrorCode::CannotOpenFileError);
  return EXIT_SUCCESS;
}

/**
 * Decode SPZ v3 quaternions as WXYZ for every largest-component index and signs.
 */
int TestVersion3Rotations()
{
  vtkNew<vtkSPZReader> reader;
  vtkNew<vtkMemoryResourceStream> memory;
  reader->SetStream(memory);
  // SPZ v3 stores XYZW quaternions, but the reader exposes WXYZ. Exercise
  // each omitted (largest) component and a signed, nontrivial rotation so
  // normalization alone cannot hide a component-order error.
  const uint32_t rotations[] = { 0u, 1u << 30, 2u << 30, 3u << 30,
    (3u << 30) | (128u << 20) | (1u << 29) | (256u << 10) | 384u | (1u << 9) };
  for (int index = 0; index < static_cast<int>(std::size(rotations)); ++index)
  {
    auto compressed = Gzip(MakeVersion3Payload(rotations[index]));
    CHECK(!compressed.empty());
    memory->SetBuffer(std::move(compressed));
    reader->Update();
    CHECK(CheckGaussianArrays(reader->GetOutput(), 1, 0) == EXIT_SUCCESS);
    double expected[4] = {};
    if (index < 4)
    {
      expected[index == 3 ? 0 : index + 1] = 1;
    }
    else
    {
      const double unit = 1.0 / (511.0 * std::sqrt(2.0));
      expected[1] = -128 * unit;
      expected[2] = 256 * unit;
      expected[3] = -384 * unit;
      expected[0] = std::sqrt(
        1 - expected[1] * expected[1] - expected[2] * expected[2] - expected[3] * expected[3]);
    }
    auto* rotation = reader->GetOutput()->GetPointData()->GetArray("rotation");
    for (int component = 0; component < 4; ++component)
    {
      CHECK(std::abs(rotation->GetComponent(0, component) - expected[component]) <= 1.e-6);
    }
  }

  return EXIT_SUCCESS;
}

/**
 * Reject incomplete or oversized payloads, invalid headers, and unsupported SH parameters.
 */
int TestInvalidStreams()
{
  vtkNew<vtkSPZReader> reader;
  vtkNew<vtkMemoryResourceStream> memory;
  reader->SetStream(memory);
  vtkNew<vtkTest::ErrorObserver> errors;
  vtkNew<vtkTest::ErrorObserver> executiveErrors;
  reader->AddObserver(vtkCommand::ErrorEvent, errors);
  reader->GetExecutive()->AddObserver(vtkCommand::ErrorEvent, executiveErrors);
  for (int invalid = 0; invalid < 5; ++invalid)
  {
    std::vector<unsigned char> header(16, 0);
    header[0] = 'N';
    header[1] = 'G';
    header[2] = 'S';
    header[3] = 'P';
    header[4] = 2; // Version 2.
    header[8] = 1; // One point, but its attributes are absent.
    header[12] = invalid == 1 ? 4 : 0;
    header[13] = invalid == 2 ? 255 : 12;
    if (invalid == 3)
    {
      header.resize(8);
    }
    else if (invalid == 4)
    {
      // A highly compressible payload far larger than the header allows.
      header.resize(64 << 20, 0);
    }
    auto compressed = Gzip(header);
    CHECK(!compressed.empty());
    memory->SetBuffer(std::move(compressed));
    reader->Update();
    const char* message = "Invalid SPZ SH degree or fractional-bit count";
    unsigned long code = vtkErrorCode::FileFormatError;
    if (invalid == 0 || invalid == 4)
    {
      message = "Invalid SPZ payload size";
    }
    else if (invalid == 3)
    {
      message = "Truncated SPZ header";
      code = vtkErrorCode::PrematureEndOfFileError;
    }
    CHECK(errors->CheckErrorMessage(message) == 0);
    CHECK(reader->GetErrorCode() == code);
    CHECK(reader->GetOutput()->GetNumberOfPoints() == 0);
  }
  return EXIT_SUCCESS;
}

/**
 * Probe and read a valid file through a stream that returns fewer bytes than requested.
 */
int TestShortReads()
{
  const auto compressed = Gzip(MakeVersion3Payload(0));
  CHECK(!compressed.empty());
  vtkNew<ChunkedStream> stream;
  stream->SetBuffer(compressed.data(), compressed.size());
  vtkNew<vtkSPZReader> reader;
  reader->SetStream(stream);
  for (std::size_t chunkSize : { 1, 16 })
  {
    stream->ChunkSize = chunkSize;
    CHECK(vtkSPZReader::CanReadFile(stream));
    reader->Modified();
    reader->Update();
    CHECK(reader->GetErrorCode() == vtkErrorCode::NoError);
    CHECK(CheckGaussianArrays(reader->GetOutput(), 1, 0) == EXIT_SUCCESS);
  }
  return EXIT_SUCCESS;
}

/**
 * Accept only gzip data holding an SPZ header with a supported version, and
 * preserve the stream position either way.
 */
int TestCanReadFile()
{
  const auto valid = MakeVersion3Payload(0);
  auto version1 = valid;
  version1[4] = 1;
  auto version4 = valid;
  version4[4] = 4;
  const std::vector<unsigned char> headerOnly(valid.begin(), valid.begin() + 16);
  const std::vector<unsigned char> shortHeader(valid.begin(), valid.begin() + 8);
  const std::vector<unsigned char> text(100, 'a');
  auto truncated = Gzip(valid);
  truncated.resize(12);
  const struct
  {
    std::vector<unsigned char> Data;
    bool Readable;
  } cases[] = { { Gzip(valid), true }, { Gzip(headerOnly), true }, { Gzip(version1), false },
    { Gzip(version4), false }, { Gzip(shortHeader), false }, { Gzip(text), false },
    { Gzip({}), false }, { truncated, false }, { valid, false } };
  for (const auto& testCase : cases)
  {
    CHECK(!testCase.Data.empty());
    vtkNew<vtkMemoryResourceStream> stream;
    stream->SetBuffer(testCase.Data.data(), testCase.Data.size());
    stream->Seek(7, vtkResourceStream::SeekDirection::Begin);
    CHECK(vtkSPZReader::CanReadFile(stream) == testCase.Readable);
    CHECK(stream->Tell() == 7);
  }
  return EXIT_SUCCESS;
}
}

int TestSPZReader(int argc, char* argv[])
{
  CHECK(TestFileAndStreamInput(argc, argv) == EXIT_SUCCESS);
  CHECK(TestInvalidFiles(argc, argv) == EXIT_SUCCESS);
  CHECK(TestVersion3Rotations() == EXIT_SUCCESS);
  CHECK(TestInvalidStreams() == EXIT_SUCCESS);
  CHECK(TestShortReads() == EXIT_SUCCESS);
  CHECK(TestCanReadFile() == EXIT_SUCCESS);
  return EXIT_SUCCESS;
}
