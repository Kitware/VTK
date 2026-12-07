// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "vtkNew.h"
#include "vtkObject.h"
#include "vtkPTSReader.h"
#include "vtkTestUtilities.h"

#include <fstream>
#include <iostream>
#include <string>

int TestPTSReaderInvalid(int argc, char* argv[])
{
  char* tempDir = vtkTestUtilities::GetTemporaryDir(argc, argv);
  if (!tempDir)
  {
    std::cerr << "No temporary directory available\n";
    return EXIT_FAILURE;
  }

  const std::string filename = std::string(tempDir) + "/TestPTSReaderInvalid.pts";
  delete[] tempDir;

  {
    std::ofstream out(filename.c_str());
    if (!out)
    {
      std::cerr << "Could not write " << filename << "\n";
      return EXIT_FAILURE;
    }
    // The header count is 2, so the loop parses both point lines.
    out << "2\n"
           "1 2 3\n"
           "bad line\n";
  }

  vtkNew<vtkPTSReader> reader;
  reader->SetFileName(filename.c_str());

  // The invalid line is reported with vtkErrorMacro. Hide that expected message so the
  // test harness does not treat "ERROR:" as a failure.
  const vtkTypeBool previousWarningDisplay = vtkObject::GetGlobalWarningDisplay();
  vtkObject::GlobalWarningDisplayOff();
  const bool updated = reader->Update();
  vtkObject::SetGlobalWarningDisplay(previousWarningDisplay);

  if (updated)
  {
    std::cerr << "Expected Update() to return 0 for an invalid point line\n";
    return EXIT_FAILURE;
  }

  return EXIT_SUCCESS;
}
