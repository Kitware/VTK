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
#include "vtkSplatReader.h"
#include "vtkTestErrorObserver.h"
#include "vtkTestUtilities.h"
#include <cstdlib>
#include <memory>
#include <string>

#define CHECK(condition)                                                                           \
  do                                                                                               \
  {                                                                                                \
    if (!(condition))                                                                              \
    {                                                                                              \
      std::cerr << "Line " << __LINE__ << ": check failed: " #condition << std::endl;              \
      return EXIT_FAILURE;                                                                         \
    }                                                                                              \
  } while (false)

namespace
{
/**
 * Check SPLAT file and stream loading, decoded arrays and the first record,
 * stream precedence, and preservation of the stream position when probing.
 */
int TestFileAndStreamInput(int argc, char* argv[])
{
  auto name = std::unique_ptr<char[]>(
    vtkTestUtilities::ExpandDataFileName(argc, argv, "Data/GaussianSplatting/bicycle_small.splat"));
  vtkNew<vtkFileResourceStream> stream;
  CHECK(stream->Open(name.get()));
  stream->Seek(7, vtkResourceStream::SeekDirection::Begin);
  CHECK(vtkSplatReader::CanReadFile(stream));
  CHECK(stream->Tell() == 7);
  CHECK(vtkSplatReader::CanReadFile(name.get()));
  CHECK(!vtkSplatReader::CanReadFile(static_cast<vtkResourceStream*>(nullptr)));
  CHECK(!vtkSplatReader::CanReadFile(static_cast<const char*>(nullptr)));
  CHECK(!vtkSplatReader::CanReadFile("does-not-exist.splat"));
  vtkNew<vtkSplatReader> reader;
  // A valid stream must take precedence over an invalid filename.
  reader->SetFileName("does-not-exist.splat");
  reader->SetStream(stream);
  reader->Update();
  CHECK(CheckGaussianArrays(reader->GetOutput(), 52293, 0) == EXIT_SUCCESS);
  double point[3];
  reader->GetOutput()->GetPoint(0, point);
  auto* arrays = reader->GetOutput()->GetPointData();
  CHECK(std::abs(point[0] - (-0.0727400556)) <= 1.e-7);
  CHECK(std::abs(point[1] - 0.7072473764) <= 1.e-7);
  CHECK(std::abs(point[2] - 0.6646610498) <= 1.e-7);
  CHECK(std::abs(arrays->GetArray("scale")->GetComponent(0, 0) - 0.000501643226) <= 1.e-9);
  CHECK(arrays->GetScalars()->GetComponent(0, 3) == 186);
  CHECK(arrays->GetArray("rotation")->GetComponent(0, 0) == (231.f - 128.f) / 128.f);
  reader->SetStream(nullptr);
  reader->SetFileName(name.get());
  reader->Update();
  CHECK(CheckGaussianArrays(reader->GetOutput(), 52293, 0) == EXIT_SUCCESS);
  return EXIT_SUCCESS;
}

/**
 * Reject malformed, empty, and missing files and non-seekable streams, setting
 * the matching error code. Decode degenerate records with a warning.
 */
int TestInvalidInput(int argc, char* argv[])
{
  vtkNew<vtkSplatReader> reader;
  vtkNew<vtkFileResourceStream> stream;
  vtkNew<vtkTest::ErrorObserver> errors;
  vtkNew<vtkTest::ErrorObserver> executiveErrors;
  reader->AddObserver(vtkCommand::ErrorEvent, errors);
  reader->AddObserver(vtkCommand::WarningEvent, errors);
  reader->GetExecutive()->AddObserver(vtkCommand::ErrorEvent, executiveErrors);
  for (const char* file : { "invalid.splat", "empty.splat" })
  {
    const std::string relative = std::string("Data/GaussianSplatting/") + file;
    auto name =
      std::unique_ptr<char[]>(vtkTestUtilities::ExpandDataFileName(argc, argv, relative.c_str()));
    CHECK(stream->Open(name.get()));
    CHECK(!vtkSplatReader::CanReadFile(stream));
    CHECK(!vtkSplatReader::CanReadFile(name.get()));
    reader->SetFileName(name.get());
    reader->Update();
    CHECK(errors->CheckErrorMessage("Invalid SPLAT size") == 0);
    CHECK(reader->GetErrorCode() == vtkErrorCode::FileFormatError);
    CHECK(reader->GetOutput()->GetNumberOfPoints() == 0);
  }
  reader->SetFileName("does-not-exist.splat");
  reader->Update();
  CHECK(errors->CheckErrorMessage("Cannot open file") == 0);
  CHECK(reader->GetErrorCode() == vtkErrorCode::CannotOpenFileError);
  reader->SetFileName(nullptr);
  reader->Update();
  CHECK(errors->CheckErrorMessage("No file name or stream") == 0);
  CHECK(reader->GetErrorCode() == vtkErrorCode::NoFileNameError);
  // A record with zero scales fails probing but is decoded, with a warning.
  unsigned char degenerate[32] = {};
  vtkNew<vtkMemoryResourceStream> memory;
  memory->SetBuffer(degenerate, sizeof(degenerate));
  CHECK(!vtkSplatReader::CanReadFile(memory));
  reader->SetStream(memory);
  reader->Update();
  CHECK(errors->CheckWarningMessage("1 of 1 SPLAT records") == 0);
  CHECK(reader->GetErrorCode() == vtkErrorCode::NoError);
  CHECK(reader->GetOutput()->GetNumberOfPoints() == 1);
  CHECK(reader->GetOutput()->GetPointData()->GetArray("scale")->GetComponent(0, 0) == 0);
  vtkNew<NonSeekableStream> nonSeekable;
  CHECK(!vtkSplatReader::CanReadFile(nonSeekable));
  reader->SetStream(nonSeekable);
  reader->Update();
  CHECK(errors->CheckErrorMessage("requires a seekable stream") == 0);
  CHECK(reader->GetErrorCode() == vtkErrorCode::CannotOpenFileError);
  return EXIT_SUCCESS;
}
}

int TestSplatReader(int argc, char* argv[])
{
  CHECK(TestFileAndStreamInput(argc, argv) == EXIT_SUCCESS);
  CHECK(TestInvalidInput(argc, argv) == EXIT_SUCCESS);
  return EXIT_SUCCESS;
}
